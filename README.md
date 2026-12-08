# libfdkaac
This filter decodes xHE-AAC / MPEG-D USAC audio from MP4/M4A files with the Fraunhofer FDK AAC library. Loudness normalisation and DRC are off: the output is the coded signal.

The filter takes the USAC stream that `isobmff` extracts (an AAC track whose
AudioSpecificConfig carries object type 42) and outputs 16-bit PCM. Plain AAC
(LC, HE-AAC, HE-AAC v2) stays with `libfaad`. The encoder priming signalled by
the edit list is removed; the end of the edit list is not applied.

Licensing: the filter sources are LGPL-2.1-or-later, the FDK AAC library is
under its own licence, which grants no patent rights. See [LICENCE](LICENCE).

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

Once built, you can use and distribute libfdkaac_1.wasm with your universal tags.

## Documentation

For more details, please visit our documentation at https://bevara.com/documentation/develop/.
