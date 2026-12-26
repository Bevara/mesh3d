# mesh3d
This filter draws 3D models as a picture of 1024 x 768 pixels: STL, Wavefront OBJ, PLY, glTF 2.0 (GLB, or glTF with its data inside), 3MF, FBX, USD (USDZ, or a single .usdc or .usda), the clouds of points of LAS, LAZ and E57, and the crystals, molecules and proteins of CIF. In an interactive canvas, the model is composed as a scene that is turned by hand.

The model is seen from the front, 30 degrees to the right and 25 above, in
parallel projection, and fills the picture on a white background. A file without
colours is drawn in grey.

| Format | Read | Not read |
|---|---|---|
| STL | binary and text, colours of VisCAM and Materialise Magics | |
| OBJ | faces of any size, normals, colours after the coordinates | materials and textures, which are in other files |
| PLY | text and binary (both byte orders), normals, colours, clouds of points | triangle strips |
| glTF 2.0 | GLB, or glTF with its data inside; materials, JPEG and PNG textures, skins and morph targets at rest | data in other files, Draco and meshopt compression, animations |
| 3MF | core, colours and textures, objects in other parts (production) | beam lattices, composite materials |
| FBX | binary and text, versions 3000 to 7700; materials, JPEG and PNG textures inside the file, vertex colours, skins and blend shapes at rest, first level of detail | textures in other files, NURBS, subdivision (the base mesh is drawn), animations |
| USD | USDZ, .usdc and .usda with everything inside; references, payloads, inherits, specializes, variants, instances; meshes, simple shapes, points; UsdPreviewSurface with JPEG and PNG textures; skeletons at the first time sample | what is in other files, subdivision (the base mesh is drawn), blend shapes, curves, NURBS, volumes, MaterialX, animations |
| LAS, LAZ | versions 1.0 to 1.4, point formats 0 to 10, LAZ of LASzip 2 and later, COPC (over 3 million points, only the levels that the picture needs are decompressed); colours, or else a scale by height from blue to red | LAZ of point formats 4 and 5 (waveforms) and of LASzip 1; coordinate systems, except that degrees are brought to metres |
| E57 | every scan of the file, brought together by its position; X, Y, Z or distances and angles, in whole numbers of any size or floats; colours, or else the light sent back in greys, or a scale by height | the pictures that the scanner took, the checksums, scans that keep text with each point |
| CIF, mmCIF | crystals: symmetry operations, atoms in several places (the first is drawn), molecules made whole, edges of the cell; proteins and nucleic acids: a tube per chain, ligands; components of the Protein Data Bank | a crystal with a space group and no symmetry operations, magnetic and modulated structures, helices and sheets as ribbons, water of proteins |

In a CIF file, two atoms are bonded when they are as close as their covalent
radii allow: the bonds that the file may list are not read. A salt, a metal or a
framework is cut at the unit cell.

In a LAS or LAZ file, the points marked as noise or withheld are left out, and in
E57 those marked as invalid. Above 3 million points, one out of a few is drawn.

The renderer is in software: no WebGL is needed.

## In a canvas

```html
<canvas is="universal-canvas_1" using="mm_solver_1.0.15" with="mesh3d_1"
        data-url="https://example.org/model.glb" interactive></canvas>
```

With `interactive`, the module gives the model to the compositor of GPAC as a
scene, 640 x 480: a drag turns it, the wheel brings it closer. This needs WebGL
and the full solver, `mm_solver_1.0.9` or later. The first view is the one of the picture, in
perspective.

What differs from the picture:

- a texture is drawn at 1024 x 1024 at most, or 2048 x 2048 with all its repetitions, and repeats up to 16 times on each axis;
- the colours of the vertices are left out where there is a texture;
- a cloud is drawn with 80,000 points at most.

## Requirements

[CMake](https://cmake.org/) is used as a build system. To install it, follow
[Debian build instructions](developing_in_debian.md).

[Emscripten SDK](https://emscripten.org/) is required for building
WebAssembly artifacts. To install it, follow the
[Download and Install](https://emscripten.org/docs/getting_started/downloads.html)
guide:

```bash
cd $OPT

# Get the emsdk repo.
git clone https://github.com/emscripten-core/emsdk.git

# Enter that directory.
cd emsdk

# Download and install the latest SDK tools.
./emsdk install latest

# Make the "latest" SDK "active" for the current user. (writes ~/.emscripten file)
./emsdk activate latest
```

## Building the accessor

```bash
# Setup EMSDK and other environment variables. In practice EMSDK is set to be
# $OPT/emsdk.
source $OPT/emsdk/emsdk_env.sh

# Assuming you are in the root level of the cloned repo :
emcmake cmake .
emmake make
```

Once built, you can use and distribute mesh3d_1.wasm with your universal tags.

## Documentation

For more details, please visit our documentation at https://bevara.com/documentation/develop/.
