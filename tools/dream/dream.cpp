// The engine's command-line tool (ADR 0045, ADR 0113):
//
//     dream new <name> [--path <folder>] [--id <application id>] [--title <title>]
//     dream update [--path <folder>] [--check]
//     dream upload-key <folder>
//     dream version
//
// `new` copies the SDK's project template, templates/game, into a folder of the game's own, which
// becomes its repository: it builds with find_package(DreamEngine), from wherever the SDK is.
// `update` brings a game made that way in step with this tool's SDK: its vcpkg.json lists the SDK's
// libraries at the SDK's baseline, keeping the game's own, and its find_package asks for the SDK's
// version line. `upload-key` makes the key a game's Android releases are signed with for Google
// Play (ADR 0136), in a folder outside every repository.

#include "dream/core/version.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <random>
#include <regex>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <yyjson.h>

#ifdef _WIN32
#include <windows.h>
// After windows.h, which it needs.
#include <sddl.h>
#else
#include <sys/stat.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#endif

namespace fs = std::filesystem;
namespace core = dream::core;

namespace {

void print(std::string_view text) {
    std::fwrite(text.data(), 1, text.size(), stdout);
}

int fail(std::string_view message) {
    std::fflush(stdout);
    std::fprintf(stderr, "dream: %.*s\n", static_cast<int>(message.size()), message.data());
    return 1;
}

constexpr std::string_view k_usage =
    "Usage:\n"
    "  dream new <name> [--path <folder>] [--id <application id>] [--title <title>]\n"
    "      Makes a game project in <folder>, ./<name> by default. <name> is lowercase letters,\n"
    "      digits and underscores, starting with a letter. The application ID, which Android\n"
    "      and the stores use, is com.example.<name> unless given.\n"
    "  dream update [--path <folder>] [--check]\n"
    "      Brings the game in <folder>, . by default, in step with this SDK: its vcpkg.json gets\n"
    "      the SDK's libraries and baseline, keeping the game's own, and its CMakeLists.txt asks\n"
    "      for the SDK's version line. --check changes nothing, and fails if anything would.\n"
    "  dream upload-key <folder>\n"
    "      Makes the key that signs a game's Android releases for Google Play, in <folder>, a new\n"
    "      one outside every repository that only you can read. DREAM_ANDROID_SIGNING then names\n"
    "      its signing.properties. Needs a JDK, from JAVA_HOME or the PATH.\n"
    "  dream version\n"
    "      Prints the engine's version.\n";

std::optional<fs::path> executable_path() {
#ifdef _WIN32
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length =
            GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) {
            return std::nullopt;
        }
        if (length < buffer.size()) {
            buffer.resize(length);
            return fs::path(buffer);
        }
        buffer.resize(buffer.size() * 2);
    }
#elif defined(__APPLE__)
    std::uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string buffer(size, '\0');
    if (_NSGetExecutablePath(buffer.data(), &size) != 0) {
        return std::nullopt;
    }
    return fs::path(buffer.c_str());
#else
    std::error_code error;
    fs::path path = fs::read_symlink("/proc/self/exe", error);
    if (error) {
        return std::nullopt;
    }
    return path;
#endif
}

// An environment variable holding a path; Windows' is read as UTF-16, for any folder name.
std::optional<fs::path> environment_path([[maybe_unused]] const wchar_t* wide_name,
                                         [[maybe_unused]] const char* name) {
#ifdef _WIN32
    const DWORD size = GetEnvironmentVariableW(wide_name, nullptr, 0);
    if (size == 0) {
        return std::nullopt;
    }
    std::wstring value(size, L'\0');
    const DWORD length = GetEnvironmentVariableW(wide_name, value.data(), size);
    if (length == 0 || length >= size) {
        return std::nullopt;
    }
    value.resize(length);
    return fs::path(value);
#else
    const char* const value = std::getenv(name);
    if (value == nullptr || *value == '\0') {
        return std::nullopt;
    }
    return fs::path(value);
#endif
}

bool is_sdk(const fs::path& folder) {
    std::error_code error;
    return fs::exists(folder / "templates" / "game" / "CMakeLists.txt", error) &&
           fs::exists(folder / "cmake" / "DreamEngineConfig.cmake", error);
}

// The SDK this tool belongs to: the folder above its bin folder when it is installed, the engine's
// checkout when it was built there, or else DREAM_ENGINE_SDK.
std::optional<fs::path> find_sdk() {
    if (const std::optional<fs::path> self = executable_path()) {
        const fs::path above = self->parent_path().parent_path();
        if (is_sdk(above)) {
            return above;
        }
    }
#ifdef DREAM_ENGINE_SOURCE_DIR
    if (is_sdk(DREAM_ENGINE_SOURCE_DIR)) {
        return fs::path(DREAM_ENGINE_SOURCE_DIR);
    }
#endif
    if (const std::optional<fs::path> variable =
            environment_path(L"DREAM_ENGINE_SDK", "DREAM_ENGINE_SDK");
        variable.has_value() && is_sdk(*variable)) {
        return variable;
    }
    return std::nullopt;
}

bool valid_name(std::string_view name) {
    if (name.empty() || name.size() > 40 || name.front() < 'a' || name.front() > 'z') {
        return false;
    }
    return std::ranges::all_of(name, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
    });
}

// Dot-separated parts, each starting with a letter, of letters, digits and underscores, as
// Android requires; at least two parts.
bool valid_application_id(std::string_view id) {
    std::size_t parts = 0;
    std::size_t start = 0;
    while (start <= id.size()) {
        const std::size_t dot = std::min(id.find('.', start), id.size());
        const std::string_view part = id.substr(start, dot - start);
        if (part.empty() || std::isalpha(static_cast<unsigned char>(part.front())) == 0 ||
            !std::ranges::all_of(part, [](char c) {
                return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
            })) {
            return false;
        }
        ++parts;
        start = dot + 1;
    }
    return parts >= 2;
}

// "my_game" becomes "My Game".
std::string title_from(std::string_view name) {
    std::string title;
    bool word_start = true;
    for (const char c : name) {
        if (c == '_') {
            title += ' ';
            word_start = true;
        } else {
            title += word_start
                         ? static_cast<char>(std::toupper(static_cast<unsigned char>(c)))
                         : c;
            word_start = false;
        }
    }
    return title;
}

// Files whose text carries the template's placeholders. Others, such as models and images, are
// copied byte for byte.
bool is_text(const fs::path& path) {
    const std::string extension = path.extension().string();
    const std::string name = path.filename().string();
    constexpr std::string_view k_text[] = {".txt", ".cmake", ".json", ".toml", ".cpp", ".h",
                                           ".md",  ".rml",   ".rcss", ".slang", ".yml", ".yaml"};
    return name == ".gitignore" || name == ".gitattributes" ||
           std::ranges::find(k_text, extension) != std::end(k_text);
}

std::string replace_all(std::string text,
                        const std::vector<std::pair<std::string, std::string>>& replacements) {
    for (const auto& [from, to] : replacements) {
        for (std::size_t at = text.find(from); at != std::string::npos;
             at = text.find(from, at + to.size())) {
            text.replace(at, from.size(), to);
        }
    }
    return text;
}

std::optional<std::string> read_text(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return std::nullopt;
    }
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

bool write_text(const fs::path& path, std::string_view text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.close();
    return static_cast<bool>(out);
}

using JsonDoc = std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)>;
using MutableJsonDoc = std::unique_ptr<yyjson_mut_doc, decltype(&yyjson_mut_doc_free)>;

// A JSON file, or why it can't be read.
std::optional<JsonDoc> read_json(const fs::path& path, std::string& problem) {
    const std::optional<std::string> text = read_text(path);
    if (!text.has_value()) {
        problem = std::format("Could not read '{}'", path.string());
        return std::nullopt;
    }
    yyjson_read_err error{};
    JsonDoc doc(yyjson_read_opts(const_cast<char*>(text->data()), text->size(), 0, nullptr, &error),
                &yyjson_doc_free);
    if (doc == nullptr || !yyjson_is_obj(yyjson_doc_get_root(doc.get()))) {
        problem = std::format("'{}' isn't a JSON object: {} at byte {}", path.string(),
                              error.msg != nullptr ? error.msg : "not an object", error.pos);
        return std::nullopt;
    }
    return doc;
}

std::string_view json_text(yyjson_val* value) {
    const char* const text = yyjson_get_str(value);
    return text != nullptr ? std::string_view(text, yyjson_get_len(value)) : std::string_view();
}

// A vcpkg dependency's or override's name: the entry itself, or its "name".
std::string_view entry_name(yyjson_val* entry) {
    return yyjson_is_str(entry) ? json_text(entry) : json_text(yyjson_obj_get(entry, "name"));
}

bool is_version_key(std::string_view key) {
    return key == "version" || key == "version-semver" || key == "version-string" ||
           key == "version-date";
}

// Entries of a vcpkg array, such as dependencies or overrides, by name.
std::set<std::string, std::less<>> entry_names(yyjson_val* array) {
    std::set<std::string, std::less<>> names;
    std::size_t index = 0;
    std::size_t count = 0;
    yyjson_val* entry = nullptr;
    yyjson_arr_foreach(array, index, count, entry) {
        names.emplace(entry_name(entry));
    }
    return names;
}

// A game's vcpkg.json, made from the SDK's (ADR 0113). The SDK's lists the engine's libraries at
// the versions the engine is tested with; the game's gets them all, at the SDK's baseline, but the
// engine's test framework, unless the game lists it itself, and without the engine's license,
// which isn't the game's. From the game's existing manifest, when there is one, it keeps its name,
// version and other fields of its own, and dependencies, overrides and features that the SDK
// doesn't have, which `kept` lists; with none, the game is `package` at version 0.1.0.
struct GameManifest {
    std::string text;
    std::vector<std::string> added;
    std::vector<std::string> kept;
};

std::optional<GameManifest> game_manifest(yyjson_val* sdk, yyjson_val* game,
                                          std::string_view package) {
    constexpr std::string_view k_test_framework = "doctest";
    MutableJsonDoc doc(yyjson_mut_doc_new(nullptr), &yyjson_mut_doc_free);
    yyjson_mut_doc* const out = doc.get();
    yyjson_mut_val* const root = yyjson_mut_obj(out);
    yyjson_mut_doc_set_root(out, root);
    GameManifest result;

    const auto add = [&](std::string_view key, yyjson_mut_val* value) {
        yyjson_mut_obj_add(root, yyjson_mut_strncpy(out, key.data(), key.size()), value);
    };
    // Entries of the SDK's array, then the game's that it doesn't name.
    const auto merged_array = [&](yyjson_val* from_sdk, yyjson_val* from_game, bool keep_tests) {
        yyjson_mut_val* const array = yyjson_mut_arr(out);
        std::size_t index = 0;
        std::size_t count = 0;
        yyjson_val* entry = nullptr;
        yyjson_arr_foreach(from_sdk, index, count, entry) {
            if (keep_tests || entry_name(entry) != k_test_framework) {
                yyjson_mut_arr_append(array, yyjson_val_mut_copy(out, entry));
            }
        }
        const auto sdk_names = entry_names(from_sdk);
        yyjson_arr_foreach(from_game, index, count, entry) {
            if (!sdk_names.contains(entry_name(entry))) {
                yyjson_mut_arr_append(array, yyjson_val_mut_copy(out, entry));
                result.kept.emplace_back(entry_name(entry));
            }
        }
        return array;
    };

    bool version_written = false;
    std::size_t index = 0;
    std::size_t count = 0;
    yyjson_val* key = nullptr;
    yyjson_val* value = nullptr;
    yyjson_obj_foreach(sdk, index, count, key, value) {
        const std::string_view name = json_text(key);
        if (name == "license") {
            continue;
        }
        if (name == "name") {
            const std::string_view game_name = json_text(yyjson_obj_get(game, "name"));
            const std::string_view chosen = game_name.empty() ? package : game_name;
            add(name, yyjson_mut_strncpy(out, chosen.data(), chosen.size()));
        } else if (is_version_key(name)) {
            if (version_written) {
                continue;
            }
            version_written = true;
            std::size_t game_index = 0;
            std::size_t game_count = 0;
            yyjson_val* game_key = nullptr;
            yyjson_val* game_value = nullptr;
            bool game_has_version = false;
            yyjson_obj_foreach(game, game_index, game_count, game_key, game_value) {
                if (is_version_key(json_text(game_key))) {
                    add(json_text(game_key), yyjson_val_mut_copy(out, game_value));
                    game_has_version = true;
                }
            }
            if (!game_has_version) {
                add("version-semver", yyjson_mut_str(out, "0.1.0"));
            }
        } else if (name == "dependencies") {
            yyjson_val* const game_dependencies = yyjson_obj_get(game, "dependencies");
            add(name, merged_array(value, game_dependencies,
                                   entry_names(game_dependencies).contains(k_test_framework)));
            const auto before = entry_names(game_dependencies);
            std::size_t dependency_index = 0;
            std::size_t dependency_count = 0;
            yyjson_val* dependency = nullptr;
            yyjson_arr_foreach(value, dependency_index, dependency_count, dependency) {
                const std::string_view dependency_name = entry_name(dependency);
                if (game != nullptr && dependency_name != k_test_framework &&
                    !before.contains(dependency_name)) {
                    result.added.emplace_back(dependency_name);
                }
            }
        } else if (name == "overrides") {
            add(name, merged_array(value, yyjson_obj_get(game, "overrides"), true));
        } else if (name == "features" && yyjson_is_obj(value)) {
            yyjson_mut_val* const features = yyjson_val_mut_copy(out, value);
            std::size_t feature_index = 0;
            std::size_t feature_count = 0;
            yyjson_val* feature = nullptr;
            yyjson_val* description = nullptr;
            yyjson_obj_foreach(yyjson_obj_get(game, "features"), feature_index, feature_count,
                               feature, description) {
                if (yyjson_obj_get(value, yyjson_get_str(feature)) == nullptr) {
                    yyjson_mut_obj_add(features, yyjson_val_mut_copy(out, feature),
                                       yyjson_val_mut_copy(out, description));
                    result.kept.push_back(std::format("feature {}", json_text(feature)));
                }
            }
            add(name, features);
        } else {
            add(name, yyjson_val_mut_copy(out, value));
        }
    }
    // The game's own fields, such as its license or description, and any the SDK lacks.
    yyjson_obj_foreach(game, index, count, key, value) {
        const std::string_view name = json_text(key);
        if (yyjson_mut_obj_getn(root, name.data(), name.size()) == nullptr &&
            !(is_version_key(name) && version_written)) {
            add(name, yyjson_val_mut_copy(out, value));
        }
    }

    std::size_t length = 0;
    char* const written = yyjson_mut_write(
        out, YYJSON_WRITE_PRETTY_TWO_SPACES | YYJSON_WRITE_NEWLINE_AT_END, &length);
    if (written == nullptr) {
        return std::nullopt;
    }
    result.text.assign(written, length);
    std::free(written);
    return result;
}

// The SDK's vcpkg.json, or why it can't be read.
std::optional<JsonDoc> sdk_manifest(const fs::path& sdk, std::string& problem) {
    return read_json(sdk / "vcpkg.json", problem);
}

int make_project(const std::vector<std::string_view>& arguments) {
    if (arguments.empty()) {
        return fail("`new` needs the game's name. Run `dream help`.");
    }
    const std::string name(arguments[0]);
    if (!valid_name(name)) {
        return fail(std::format("'{}' can't be a game's name: use lowercase letters, digits and "
                                "underscores, starting with a letter, at most 40 in all",
                                name));
    }
    fs::path folder = name;
    std::string application_id = "com.example." + name;
    std::string title = title_from(name);
    for (std::size_t index = 1; index < arguments.size(); ++index) {
        const std::string_view option = arguments[index];
        if (index + 1 >= arguments.size()) {
            return fail(std::format("'{}' needs a value", option));
        }
        const std::string_view value = arguments[++index];
        if (option == "--path") {
            folder = fs::path(std::string(value));
        } else if (option == "--id") {
            application_id = value;
        } else if (option == "--title") {
            title = value;
        } else {
            return fail(std::format("Unknown option '{}'. Run `dream help`.", option));
        }
    }
    if (!valid_application_id(application_id)) {
        return fail(std::format("'{}' isn't an application ID: it needs two or more parts "
                                "separated by dots, such as com.studio.game, each starting with a "
                                "letter",
                                application_id));
    }
    if (title.empty() || title.find_first_of("\"\\\n\r") != std::string::npos) {
        return fail("The title can't be empty, or hold quotes, backslashes or line breaks");
    }

    const std::optional<fs::path> sdk = find_sdk();
    if (!sdk.has_value()) {
        return fail("The SDK's project template can't be found. Run the `dream` in an SDK's bin "
                    "folder, or set DREAM_ENGINE_SDK to the SDK's folder.");
    }
    const fs::path source = *sdk / "templates" / "game";

    std::error_code error;
    if (fs::exists(folder, error) && !fs::is_empty(folder, error)) {
        return fail(std::format("'{}' already exists and isn't empty", folder.string()));
    }

    const core::Version version = core::engine_version();
    const std::vector<std::pair<std::string, std::string>> replacements{
        {"__GAME_NAME__", name},
        {"__GAME_TITLE__", title},
        {"__APPLICATION_ID__", application_id},
        {"__ENGINE_VERSION__", std::format("{}.{}", version.major_number, version.minor_number)},
    };

    std::vector<fs::path> files;
    for (fs::recursive_directory_iterator it(source, error), end; !error && it != end;
         it.increment(error)) {
        if (it->is_regular_file(error)) {
            files.push_back(it->path());
        }
    }
    if (error) {
        return fail(std::format("Could not read the template in '{}': {}", source.string(),
                                error.message()));
    }
    std::ranges::sort(files);
    for (const fs::path& file : files) {
        const fs::path relative = fs::relative(file, source, error);
        const fs::path target = folder / replace_all(relative.generic_string(), replacements);
        fs::create_directories(target.parent_path(), error);
        if (error) {
            return fail(std::format("Could not make '{}': {}", target.parent_path().string(),
                                    error.message()));
        }
        if (is_text(file)) {
            const std::optional<std::string> text = read_text(file);
            if (!text.has_value() || !write_text(target, replace_all(*text, replacements))) {
                return fail(std::format("Could not write '{}'", target.string()));
            }
        } else if (!fs::copy_file(file, target, fs::copy_options::overwrite_existing, error)) {
            return fail(std::format("Could not write '{}': {}", target.string(), error.message()));
        }
    }

    // vcpkg names are lowercase letters, digits and dashes.
    std::string package = name;
    std::ranges::replace(package, '_', '-');
    std::string problem;
    const std::optional<JsonDoc> sdk_json = sdk_manifest(*sdk, problem);
    if (!sdk_json.has_value()) {
        return fail(problem);
    }
    const std::optional<GameManifest> manifest =
        game_manifest(yyjson_doc_get_root(sdk_json->get()), nullptr, package);
    if (!manifest.has_value() || !write_text(folder / "vcpkg.json", manifest->text)) {
        return fail(std::format("Could not make vcpkg.json from '{}'",
                                (*sdk / "vcpkg.json").string()));
    }

    const fs::path sdk_path = fs::absolute(*sdk, error).lexically_normal();
    print(std::format(
        "Made '{}' in {}, from the SDK in {}.\n"
        "\n"
        "Its presets find the SDK and vcpkg through two environment variables:\n"
        "  DREAM_ENGINE_SDK = {}\n"
        "  VCPKG_ROOT       = your vcpkg folder\n"
        "\n"
        "Then, in that folder:\n"
        "  cmake --preset windows-debug\n"
        "  cmake --build --preset windows-debug\n"
        "\n"
        "It is ready to be a repository of its own: `git init` there. See its README.md.\n",
        title, folder.string(), sdk_path.string(), sdk_path.string()));
    return 0;
}

// The version line in a game's find_package(DreamEngine <major>.<minor>[.<patch>] ...).
const std::regex& find_package_pattern() {
    static const std::regex pattern(R"(find_package\(\s*DreamEngine\s+(\d+)\.(\d+)(\.\d+)?)");
    return pattern;
}

int update_project(const std::vector<std::string_view>& arguments) {
    fs::path folder = ".";
    bool check = false;
    for (std::size_t index = 0; index < arguments.size(); ++index) {
        const std::string_view option = arguments[index];
        if (option == "--check") {
            check = true;
        } else if (option == "--path") {
            if (index + 1 >= arguments.size()) {
                return fail("'--path' needs a value");
            }
            folder = fs::path(std::string(arguments[++index]));
        } else {
            return fail(std::format("Unknown option '{}'. Run `dream help`.", option));
        }
    }
    const fs::path lists_path = folder / "CMakeLists.txt";
    const fs::path manifest_path = folder / "vcpkg.json";
    std::error_code error;
    if (!fs::exists(lists_path, error) || !fs::exists(manifest_path, error)) {
        return fail(std::format("'{}' isn't a game made with `dream new`: it needs a "
                                "CMakeLists.txt and a vcpkg.json",
                                folder.string()));
    }
    const std::optional<fs::path> sdk = find_sdk();
    if (!sdk.has_value()) {
        return fail("The SDK can't be found. Run the `dream` in an SDK's bin folder, or set "
                    "DREAM_ENGINE_SDK to the SDK's folder.");
    }

    // find_package asks for the SDK's line: its major and minor version.
    const core::Version version = core::engine_version();
    std::optional<std::string> lists = read_text(lists_path);
    if (!lists.has_value()) {
        return fail(std::format("Could not read '{}'", lists_path.string()));
    }
    std::smatch match;
    if (!std::regex_search(*lists, match, find_package_pattern())) {
        return fail(std::format("'{}' has no find_package(DreamEngine <version> ...)",
                                lists_path.string()));
    }
    int wanted_major = 0;
    int wanted_minor = 0;
    for (const auto& [group, number] : {std::pair(1, &wanted_major), std::pair(2, &wanted_minor)}) {
        const std::string digits = match[static_cast<std::size_t>(group)].str();
        if (std::from_chars(digits.data(), digits.data() + digits.size(), *number).ec !=
            std::errc{}) {
            return fail(std::format("'{}' asks for a DreamEngine version that can't be: {}",
                                    lists_path.string(), digits));
        }
    }
    const int sdk_major = static_cast<int>(version.major_number);
    const int sdk_minor = static_cast<int>(version.minor_number);
    if (std::pair(wanted_major, wanted_minor) > std::pair(sdk_major, sdk_minor)) {
        return fail(std::format("The game asks for DreamEngine {}.{}, newer than this SDK's {}: "
                                "run a newer SDK's `dream`",
                                wanted_major, wanted_minor, core::engine_version_text()));
    }
    std::vector<std::string> changes;
    std::string new_lists = *lists;
    const std::string line = std::format("{}.{}", sdk_major, sdk_minor);
    if (wanted_major != sdk_major || wanted_minor != sdk_minor) {
        new_lists.replace(static_cast<std::size_t>(match.position(0)),
                          static_cast<std::size_t>(match.length(0)),
                          std::format("find_package(DreamEngine {}", line));
        changes.push_back(
            std::format("CMakeLists.txt: find_package(DreamEngine {}), instead of {}.{}", line,
                        wanted_major, wanted_minor));
    }

    std::string problem;
    const std::optional<JsonDoc> sdk_json = sdk_manifest(*sdk, problem);
    if (!sdk_json.has_value()) {
        return fail(problem);
    }
    const std::optional<JsonDoc> game_json = read_json(manifest_path, problem);
    if (!game_json.has_value()) {
        return fail(problem);
    }
    yyjson_val* const sdk_root = yyjson_doc_get_root(sdk_json->get());
    yyjson_val* const game_root = yyjson_doc_get_root(game_json->get());
    const std::optional<GameManifest> manifest = game_manifest(sdk_root, game_root, "");
    if (!manifest.has_value()) {
        return fail("Could not write the new vcpkg.json");
    }
    std::string old_manifest = read_text(manifest_path).value_or("");
    std::erase(old_manifest, '\r');
    const bool manifest_changes = old_manifest != manifest->text;
    if (manifest_changes) {
        const std::string_view old_baseline =
            json_text(yyjson_obj_get(game_root, "builtin-baseline"));
        const std::string_view new_baseline =
            json_text(yyjson_obj_get(sdk_root, "builtin-baseline"));
        std::string summary = "vcpkg.json: the SDK's libraries";
        if (manifest->added.empty() && old_baseline == new_baseline) {
            summary = "vcpkg.json: the same libraries, in the SDK's order and layout";
        }
        if (!manifest->added.empty()) {
            summary += ", adding";
            for (const std::string& name : manifest->added) {
                summary += " " + name;
            }
        }
        if (old_baseline != new_baseline) {
            summary += std::format(", at baseline {}", new_baseline.substr(0, 12));
        }
        changes.push_back(summary);
    }

    print(std::format("DreamEngine {}, from the SDK in {}\n", core::engine_version_text(),
                      fs::absolute(*sdk, error).lexically_normal().string()));
    if (!manifest->kept.empty()) {
        std::string kept = "Kept from the game's vcpkg.json, which the SDK doesn't list:";
        for (const std::string& name : manifest->kept) {
            kept += " " + name;
        }
        print(kept + ". Remove any that only an older engine needed.\n");
    }
    if (changes.empty()) {
        print(std::format("'{}' is up to date.\n", folder.string()));
        return 0;
    }
    for (const std::string& change : changes) {
        print(std::format("{} {}\n", check ? "Would change" : "Changed", change));
    }
    if (check) {
        return fail("The game isn't up to date with this SDK: run `dream update`.");
    }
    if ((new_lists != *lists && !write_text(lists_path, new_lists)) ||
        (manifest_changes && !write_text(manifest_path, manifest->text))) {
        return fail(std::format("Could not write to '{}'", folder.string()));
    }
    print("Reconfigure the game's build to use them.\n");
    return 0;
}

// A new folder that only this user can read.
bool make_private_folder(const fs::path& folder) {
#ifdef _WIN32
    HANDLE token = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token) == 0) {
        return false;
    }
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<BYTE> user(size);
    const bool has_user =
        size > 0 && GetTokenInformation(token, TokenUser, user.data(), size, &size) != 0;
    CloseHandle(token);
    LPWSTR sid = nullptr;
    if (!has_user ||
        ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid, &sid) == 0) {
        return false;
    }
    // Protected from the folder above's permissions, with all access for this user, passed on to
    // what is made inside.
    const std::wstring permissions = std::format(L"D:P(A;OICI;FA;;;{})", sid);
    LocalFree(sid);
    SECURITY_ATTRIBUTES attributes{.nLength = sizeof(SECURITY_ATTRIBUTES)};
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
            permissions.c_str(), SDDL_REVISION_1, &attributes.lpSecurityDescriptor, nullptr) == 0) {
        return false;
    }
    const bool made = CreateDirectoryW(folder.c_str(), &attributes) != 0;
    LocalFree(attributes.lpSecurityDescriptor);
    return made;
#else
    return mkdir(folder.c_str(), S_IRWXU) == 0;
#endif
}

// Runs keytool with `arguments`, which no shell must read as anything else. The password goes
// through its environment, where other users don't see it as they would a command line.
bool run_keytool(const fs::path& keytool, const std::string& password, const fs::path& keystore,
                 std::string_view command, std::string_view arguments, const fs::path& output) {
#ifdef _WIN32
    const std::wstring line =
        std::format(L"\"\"{}\" {} -keystore \"{}\" -storepass:env DREAM_UPLOAD_KEY_PASSWORD {}",
                    keytool.wstring(), std::wstring(command.begin(), command.end()),
                    keystore.wstring(), std::wstring(arguments.begin(), arguments.end()));
    const std::wstring file =
        output.empty() ? L"\"" : std::format(L" -file \"{}\"\"", output.wstring());
    SetEnvironmentVariableW(L"DREAM_UPLOAD_KEY_PASSWORD",
                            std::wstring(password.begin(), password.end()).c_str());
    const bool done = _wsystem((line + file).c_str()) == 0;
    SetEnvironmentVariableW(L"DREAM_UPLOAD_KEY_PASSWORD", nullptr);
#else
    const std::string line =
        std::format("'{}' {} -keystore '{}' -storepass:env DREAM_UPLOAD_KEY_PASSWORD {}{}",
                    keytool.string(), command, keystore.string(), arguments,
                    output.empty() ? std::string() : std::format(" -file '{}'", output.string()));
    setenv("DREAM_UPLOAD_KEY_PASSWORD", password.c_str(), 1);
    const bool done = std::system(line.c_str()) == 0;
    unsetenv("DREAM_UPLOAD_KEY_PASSWORD");
#endif
    return done;
}

int make_upload_key(const std::vector<std::string_view>& arguments) {
    if (arguments.size() != 1 || arguments[0].starts_with("-")) {
        return fail("`upload-key` needs a new folder to put the key in. Run `dream help`.");
    }
    std::error_code error;
    fs::path folder = fs::absolute(fs::path(std::string(arguments[0])), error).lexically_normal();
    if (!folder.has_filename()) {
        folder = folder.parent_path(); // It ended in a slash.
    }
    if (folder.string().find_first_of("\"'%$`\n") != std::string::npos) {
        return fail("The folder's path can't have quotes, %, $ or `");
    }
    if (fs::exists(folder, error)) {
        return fail(std::format("'{}' already exists: a key is only ever made in a new folder, so "
                                "it replaces none",
                                folder.string()));
    }
    for (fs::path above = folder.parent_path();; above = above.parent_path()) {
        if (fs::exists(above / ".git", error)) {
            return fail(std::format("'{}' is in the repository '{}'. Keep keys outside every "
                                    "repository, whose history keeps them for good",
                                    folder.string(), above.string()));
        }
        if (above == above.parent_path()) {
            break;
        }
    }
    fs::path keytool = "keytool";
    if (const std::optional<fs::path> java = environment_path(L"JAVA_HOME", "JAVA_HOME")) {
#ifdef _WIN32
        keytool = *java / "bin" / "keytool.exe";
#else
        keytool = *java / "bin" / "keytool";
#endif
        if (!fs::exists(keytool, error)) {
            return fail(std::format("JAVA_HOME has no '{}': it must name a JDK", keytool.string()));
        }
    }
    fs::create_directories(folder.parent_path(), error);
    if (!make_private_folder(folder)) {
        return fail(std::format("Could not make '{}'", folder.string()));
    }

    constexpr std::string_view k_letters =
        "ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789";
    // The system's own randomness, on every platform this is built for.
    std::random_device random;
    std::uniform_int_distribution<std::size_t> pick(0, k_letters.size() - 1);
    std::string password;
    for (int i = 0; i < 32; ++i) {
        password += k_letters[pick(random)];
    }
    const fs::path keystore = folder / "upload.p12";
    const fs::path settings = folder / "signing.properties";
    const fs::path certificate = folder / "upload_certificate.pem";
    if (!run_keytool(keytool, password, keystore, "-genkeypair",
                     "-storetype PKCS12 -alias upload -keyalg RSA -keysize 4096 -validity 10950 "
                     "-dname \"CN=Upload key\"",
                     {}) ||
        !run_keytool(keytool, password, keystore, "-exportcert", "-rfc -alias upload",
                     certificate) ||
        !write_text(settings, std::format("# A game's upload key for Google Play (ADR 0136). Keep "
                                          "it out of every repository.\n"
                                          "storeFile=upload.p12\n"
                                          "storePassword={}\n"
                                          "keyAlias=upload\n",
                                          password))) {
        return fail(
            std::format("Could not make the key in '{}'. Is there a JDK, in JAVA_HOME or on "
                        "the PATH? Delete the folder before trying again",
                        folder.string()));
    }
    print(std::format("Made an upload key in {}, which only you can read:\n"
                      "  upload.p12              The key.\n"
                      "  signing.properties      Where it is, and its password.\n"
                      "  upload_certificate.pem  What Google Play knows it by; not a secret.\n"
                      "\n"
                      "Keep a copy of the folder in a password manager, then build releases with:\n"
                      "  DREAM_ANDROID_SIGNING = {}\n",
                      folder.string(), settings.string()));
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    const std::vector<std::string_view> arguments(argv + 1, argv + argc);
    if (arguments.empty() || arguments[0] == "help" || arguments[0] == "--help" ||
        arguments[0] == "-h") {
        print(k_usage);
        return arguments.empty() ? 2 : 0;
    }
    if (arguments[0] == "version" || arguments[0] == "--version") {
        print(std::format("DreamEngine {}\n", core::engine_version_text()));
        return 0;
    }
    if (arguments[0] == "new") {
        return make_project({arguments.begin() + 1, arguments.end()});
    }
    if (arguments[0] == "update") {
        return update_project({arguments.begin() + 1, arguments.end()});
    }
    if (arguments[0] == "upload-key") {
        return make_upload_key({arguments.begin() + 1, arguments.end()});
    }
    return fail(std::format("Unknown command '{}'. Run `dream help`.", arguments[0]));
}
