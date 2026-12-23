# 0144. Textures inside models are cooked

- Status: Accepted
- Date: 2026-12-22

## Context

The build cooked only PNG files in a `textures` folder ([ADR 0024](0024-texture-cooking.md)). Blender
exports a `.glb` with its images inside, so a normal export was drawn from PNG or JPEG: four bytes
per pixel on the GPU, four times what a cooked texture takes, with mipmaps made as it loaded. To get
cooked textures, an artist had to move the images out of the file and name them by what they held.

## Decision

The build cooks the images inside every `.glb`, with the project's texture cooker
([ADR 0043](0043-crash-uploads-and-texture-cookers.md)), and the game ships a copy of the model with
the cooked images in place of the originals. Nothing in the game or in its models changes.

- **The materials say how.** An image is cooked as a color, a normal map or linear data by how the
  model's materials use it. Its name doesn't matter.
- **The model cook tool does the work around the cooker.** `dream_model_cook images` takes the images
  out, decoded as the runtime decodes them, so JPEG works though `ktx create` reads none. The build
  runs the cooker on each, with its timeout, and `dream_model_cook pack` puts the results back.
- **Only the images' bytes change.** The tool edits their places, sizes and types in the model's
  JSON, and leaves the rest as it is, including what the engine doesn't read.
- **Levels of detail and clips are cooked from the copy**, since they name the file they were made
  from.
- **Images are cooked once.** Cooked ones are kept in the build folder by a hash of their bytes, so
  exporting a model again after moving a vertex cooks no image.

Some images stay as they are:

- One that materials use both as colors and as data, as no one cooked image is right for both. The
  build says so.
- One that nothing the engine reads uses, or that is KTX2 already.
- All of them when the project's cooker is `none`, when `DREAM_COOK_TEXTURES` or `DREAM_COOK_MODELS`
  is off, or when the platform doesn't list the cooker's texture decoder first. The last isn't an
  error, as it is for texture files, because such games built and ran before.

### Other ways

- **Reading `.gltf` files**, whose images are apart. It needs another export setting, a naming rule
  for the images, and more files for each model. Blender's default is `.glb`.
- **A file of cooked images beside the model**, as levels of detail have. The game would ship the
  originals too, or the model would have to be rewritten anyway.
- **Cooking in the tool itself**, with libktx. Projects' own cookers would no longer apply.

## Consequences

- A Blender export needs no preparation: put the `.glb` in the game's assets.
- A texture of 2048x2048 with its mipmaps takes 5.6 MB on the GPU, not 22.4 MB.
- The first build takes longer: 4.5 seconds for a model with three 2048x2048 images on the PC used
  here, and 0.3 seconds when only its geometry changed.
- Cooked images can be larger to download than JPEG, which is smaller than UASTC. `ktx2_etc1s` makes
  smaller files.
- A game can't keep one model's images as they are, as pixel art may need, except by keeping them as
  files outside a `textures` folder.
- WebP images, which Blender can export, still aren't read. The log now says so.

## What was checked

- The samples' crate, brick wall and fence, exported again by Blender 5.1 with their images inside,
  as PNG. With them in place of the originals, every sample that uses them still matches its
  reference picture on Vulkan, Direct3D 12, Direct3D 11, OpenGL and OpenGL ES.
- The brick wall with JPEG images, in the `dream_cook_model_images` test: each image's use, what is
  cooked again and what isn't, a model without images, and cooks that fail.
- A Galaxy A52s and a Redmi Note 10S, with Vulkan and the same models' images scaled to 2048x2048.
  Both draw them right. Loading the three models takes 241 ms rather than 279 on the A52s, and 366 ms
  rather than 408 on the Redmi, the means of three runs of each, taken in turns.

Not checked: Macs, iPhones and Linux.
