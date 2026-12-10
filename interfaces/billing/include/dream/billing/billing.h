#pragma once

#include "dream/core/result.h"
#include "dream/core/user_files.h"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dream::billing {

// A store's in-app purchases (ADR 0094). A purchase finishes later, after the store's own dialog,
// so nothing here waits: a game starts requests, and the results arrive as events, gathered once
// a frame by poll. The engine's backends are `null`, which sells nothing, and `local`, which sells
// the products its configuration lists and keeps them in the user folder; a game adds those of its
// stores, such as Play Billing or StoreKit, as modules of its own (ADR 0083, 0093).
//
// A game grants what a Purchased event names, then, for a consumable, calls consume, after which
// it can be bought again. Until then, and for good for a permanent product, the player owns it,
// and restore lists it, as after reinstalling the game.

enum class ProductKind {
    // Bought again and again, such as coins: consumed once granted.
    Consumable,
    // Bought once, such as a level pack or removing ads.
    Permanent,
    // Renewed by the store until the player cancels it.
    Subscription,
};

struct Product {
    // The product's name in the store, such as "coins_100".
    std::string id;
    ProductKind kind = ProductKind::Consumable;
    // As the store shows them to the player, in the player's language and currency.
    std::string title;
    std::string price;
};

struct Purchase {
    std::string product_id;
    // The store's identifier of this purchase, which consume takes.
    std::string token;
};

enum class EventKind {
    // `products` holds those of the requested products the store sells.
    Products,
    // `purchase` was bought: grant it, then consume it if it is a consumable.
    Purchased,
    // The player closed the store's dialog without buying `product_id`.
    Cancelled,
    // A request about `product_id`, or about every product when it is empty, failed, for
    // `message`.
    Failed,
    // `purchases` holds everything the player owns, answering restore.
    Restored,
    // `purchase` was consumed, and can be bought again.
    Consumed,
};

struct Event {
    EventKind kind = EventKind::Failed;
    std::string product_id;
    std::vector<Product> products;
    Purchase purchase;
    std::vector<Purchase> purchases;
    std::string message;
};

class BillingService {
public:
    static constexpr std::string_view k_module_interface = "billing";

    virtual ~BillingService() = default;

    // Whether there is a store behind it. `null` has none: it sells nothing, and every purchase
    // fails.
    [[nodiscard]] virtual bool available() const = 0;

    // Called once, before any request. `files` is the game's user folder, for a backend that keeps
    // anything between runs.
    [[nodiscard]] virtual core::Result<void> start(const core::UserFiles& files) = 0;

    // Asks for these products' titles and prices. Answered with Products, or Failed.
    virtual void request_products(std::span<const std::string> ids) = 0;

    // Opens the store's dialog for `id`. Answered with Purchased, Cancelled or Failed; Failed too
    // when the player already owns it.
    virtual void purchase(std::string_view id) = 0;

    // Asks for everything the player owns. Answered with Restored, or Failed.
    virtual void restore() = 0;

    // Uses up a consumable the game has granted. Answered with Consumed, or Failed.
    virtual void consume(const Purchase& purchase) = 0;

    // Called once a frame: appends the results that arrived since the last call to `events`.
    virtual void poll(std::vector<Event>& events) = 0;
};

} // namespace dream::billing
