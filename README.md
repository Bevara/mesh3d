# mesh3d
This filter draws 3D models as a picture of 1024 x 768 pixels: STL, Wavefront OBJ and PLY, and the models that other filters read (glTF, FBX, USD, 3MF, LAS, LAZ, E57, CIF). In an interactive canvas, the model is composed as a scene that is turned by hand.

The model is seen from the front, 30 degrees to the right and 25 above, in
parallel projection, and fills the picture on a white background. A file without
colours is drawn in grey.

| Format | Read | Not read |
|---|---|---|
| STL | binary and text, colours of VisCAM and Materialise Magics | |
| OBJ | faces of any size, normals, colours after the coordinates | materials and textures, which are in other files |
| PLY | text and binary (both byte orders), normals, colours, clouds of points | triangle strips |

The other formats are read by filters of their own, loaded for the files that need
them. Each passes the model on as it is in memory, in the layout of `mesh.h`:

| Format | Filter |
|---|---|
| glTF 2.0 | [meshgltf](https://github.com/Bevara/meshgltf) |
| FBX | [meshfbx](https://github.com/Bevara/meshfbx) |
| USD (USDZ) | [meshusd](https://github.com/Bevara/meshusd) |
| 3MF | [mesh3mf](https://github.com/Bevara/mesh3mf) |
| LAS, LAZ, E57 | [meshscan](https://github.com/Bevara/meshscan) |
| CIF, mmCIF | [meshcif](https://github.com/Bevara/meshcif) |

[gpcc](https://github.com/Bevara/gpcc) and [vpcc](https://github.com/Bevara/vpcc) give PLY,
[webifc](https://github.com/Bevara/webifc) gives glTF.

The renderer is in software: no WebGL is needed.

## In a canvas

```html
<canvas is="universal-canvas_1" using="mm_solver_1.0.15" with="meshgltf_1;mesh3d_1"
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
