# Plugins and external frameworks

OpenFG ships its own EASU/RCAS baseline, FFX/OpenFG flow generators and the
opt-in v7 neural hybrid, but it can also load external frameworks without
recompiling the layer or the companion scaler:

- **Upscaler plugins** (`kind = "upscaler"`) are selectable as
  `--filter plugin:<id>` in `openfg-scaler` and as **Framework** in OpenFG
  Control.
- **Generator plugins** (`kind = "generator"`) are selectable as
  `openfg.generator = "plugin:<id>"` in the Vulkan layer and in the Frame
  generation generator list.

This is an extension and iteration path, not a claim that third-party weights
or code are bundled or supported by OpenFG. No plugins, model weights or
third-party frameworks are shipped with OpenFG.

> **Security:** plugins are native shared libraries loaded into OpenFG
> processes with the same privileges as the application. They are not
> sandboxed. Install only plugins from sources you trust. A broken or missing
> generator plugin falls back to presenting the game's own frames; a broken
> upscaler plugin reports an error and does not silently alter output.

## Plugin folder and manifest

The user plugin root is `$OPENFG_PLUGINS_DIR`, else
`$XDG_DATA_HOME/openfg/plugins`, else `~/.local/share/openfg/plugins`:

```text
~/.local/share/openfg/plugins/
  upscalers/<id>/
    openfg-plugin.json
    libexample_upscaler.so
  generators/<id>/
    openfg-plugin.json
    libexample_generator.so
```

The manifest is JSON:

```json
{
  "format": "openfg-plugin",
  "manifest_version": 1,
  "id": "example.upscaler",
  "name": "Example nearest-neighbour upscaler",
  "plugin_version": "1.0.0",
  "kind": "upscaler",
  "abi": 1,
  "license": "MIT",
  "description": "Portable test plugin for the OpenFG upscaler ABI.",
  "scale": 0,
  "hdr": false,
  "library": "libopenfg_example_upscaler.so"
}
```

Validation rules:

- `id` is `[A-Za-z0-9._-]{1,96}` and must match its installed folder name.
- `kind` is `upscaler` or `generator`; `abi` is `1`.
- `library` is a relative path that resolves to a regular file inside the
  plugin folder. Absolute paths and `..` are rejected.
- Upscaler `scale` is `0` (arbitrary output size) or `2..4`; `hdr` must be
  `false` for the v1 SDR bridge.
- Generator `hdr` advertises whether half-float (`RGBA16F`) contexts are
  supported.

The manifest schema is implemented in `src/plugin/plugin_registry.cpp` and
`gui/openfg_shared.py`; both are used by tests.

## Installing and managing

In **OpenFG Control** (left sidebar → **Plugins** and **Upscaler**):

- **Import plugin folder…** validates a folder, warns that plugins are native
  code, and copies it into `upscalers/<id>/` or `generators/<id>/` (id taken
  from the manifest). Replacing an existing plugin requires confirmation.
- **Open plugins folder** opens the local plugin root.
- **Refresh** rescans plugins and model packages.
- Upscaler plugins appear in the Upscaler page **Framework** list; generator
  plugins appear in the Frame generation page **Generator** list. Save applies
  them to new launches.
- **Import…** next to **Installed package** on the Upscaler page copies a model
  package folder (`model.ofg` + gate JSON) into the models folder. Hugging Face
  packages can be dropped there directly as before.

From the command line:

```sh
openfg-cli plugins list [upscaler|generator]
openfg-cli plugins validate
openfg-cli plugins install /path/to/example.upscaler
openfg-cli plugins install /path/to/example.upscaler --force
openfg-cli plugins path
```

`install` requires the source folder name to match the manifest `id` and
the shared library to be present already (build/copy it beside the manifest
first). `validate` scans both kinds and reports malformed installs.

## Upscaler plugins

Header: [`include/openfg/upscaler_plugin.h`](../include/openfg/upscaler_plugin.h).

The v1 bridge is deliberately portable: `openfg-scaler` reads the captured
frame back to host memory, passes tightly packed RGBA8 rows to the plugin, and
uploads the plugin's RGBA8 output to Vulkan for presentation. It is slower
than the zero-copy built-in v7 hybrid path, which remains the default; the
bridge is for testing other model frameworks, prototypes and non-Vulkan
runtimes without touching the in-app upscaler implementation. HDR/10-bit stays
on EASU/RCAS.

Required exported C symbols:

```c
const OpenFgUpscalerPluginInfo* openfg_upscaler_plugin_info(void);
void* openfg_upscaler_plugin_create(const char* options_json,
                                    char* error, size_t error_size);
int openfg_upscaler_plugin_process(void* instance,
                                   const uint8_t* input_rgba,
                                   uint32_t input_width,
                                   uint32_t input_height,
                                   uint8_t* output_rgba,
                                   uint32_t output_width,
                                   uint32_t output_height,
                                   uint64_t frame_index,
                                   char* error, size_t error_size);
void openfg_upscaler_plugin_destroy(void* instance);
```

`openfg_upscaler_plugin_info()` must return a static `OpenFgUpscalerPluginInfo`
with `abi_version = OPENFG_UPSCALER_PLUGIN_ABI_VERSION` (1), `hdr = 0`, and
`scale` of 0 or 2..4. If `id` is non-empty it must match the manifest id.
`process()` returns 0 on success and non-zero with a NUL-terminated message in
`error` on failure. Input and output buffers are RGBA8, row-major, top-left
origin; the output dimensions are the requested scaler output extent.
`options_json` is a UTF-8 JSON object built from the current scaler values:

```json
{
  "model": "/path/to/model.onnx",
  "gate": "",
  "sharpness": 4.0,
  "preset": "balanced",
  "tile_size": 16,
  "max_neural_area": 0.06,
  "detail_gain": 1.0,
  "neural_sharpen": 0.0
}
```

A framework adapter can interpret `model`/`gate` as paths, model ids or
framework-specific options. Unknown keys must be ignored.

Using an installed upscaler plugin:

```sh
openfg-scaler --headless --source test --frames 12 --stats 0 \
  --filter plugin:example.upscaler \
  --input 320x180 --output 640x360 --dump /tmp/plugin-out.rgba

# Config form ([scaler] neural_enabled = true is still the opt-in)
# filter = "plugin:example.upscaler"
# model = ""
# gate = ""
```

In config, `filter = "plugin:<id>"` is ignored (falls back to EASU+RCAS with
a warning) unless `neural_enabled = true`, matching the opt-in rule for the
built-in hybrid. An explicit CLI `--filter plugin:<id>` is itself an opt-in
for that run. `--model` and `--gate` are optional plugin options.

Patched Gamescope supports the same installed plugins through the wrapper:

```sh
OPENFG_PLUGINS_DIR=/tmp/openfg-plugin \
openfg-scaler-gamescope --render 1280x720 --output 2560x1440 \
  --filter plugin:example.upscaler -- %command%
```

The wrapper maps this to Gamescope's `--filter openfg --openfg-plugin
example.upscaler`. Gamescope uses the same portable v1 CPU RGBA8 bridge:
input readback, `process()` on the host and output upload run synchronously
on the OpenFG queue/secondary queue and the compositor waits for completion.
It is a compatibility path, not a zero-copy high-refresh path; HDR/10-bit
inputs remain on Gamescope's built-in EASU/RCAS, and missing or broken plugins
log an error and fall back safely.

### Example upscaler plugin

[`examples/example.upscaler/upscaler.c`](../examples/example.upscaler/upscaler.c)
is a complete MIT-licensed nearest-neighbour plugin using only the C ABI. CMake
builds it as `libopenfg_example_upscaler.so` in the build directory. To try it:

```sh
cmake --build build -j"$(nproc)"
mkdir -p /tmp/openfg-plugin/example.upscaler
cp examples/example.upscaler/openfg-plugin.json /tmp/openfg-plugin/example.upscaler/
cp build/libopenfg_example_upscaler.so /tmp/openfg-plugin/example.upscaler/
OPENFG_PLUGINS_DIR=/tmp/openfg-plugin openfg-scaler \
  --headless --source test --static --frames 1 --stats 0 \
  --filter plugin:example.upscaler --input 320x180 --output 640x360 \
  --dump /tmp/openfg-plugin/out.rgba
```

## Generator plugins

Header: [`include/openfg/generator_plugin.h`](../include/openfg/generator_plugin.h).

A generator plugin owns its own Vulkan device on the selected GPU and exports
the same external resources as OpenFG's built-in backend:

- a two-layer source image (`RGBA8` SDR or `RGBA16F` HDR/10-bit), with
  `layer = iteration % 2`;
- a three-layer destination image in the same format, generated frame `i`
  written to layer `i`;
- an external timeline semaphore.

OpenFG imports the file descriptors into the application's device, copies the
real frame into the source image, calls `dispatch(total)` per frame pair and
`acquire()` once per generated frame, waits on the timeline semaphore, and
presents the selected destination layer. File descriptors returned by
`export_fds()` are owned by the caller and closed after import. The exported
images/semaphore must support `OPAQUE_FD` for same-GPU and `DMA_BUF` for
cross-GPU with timeline-semaphore semantics, matching the built-in backend.

Required C symbols are listed in the header:

```c
const OpenFgGeneratorPluginInfo* openfg_generator_plugin_info(void);
OpenFgGeneratorPluginInstance* openfg_generator_plugin_create_instance(
    const OpenFgGeneratorPluginCreateInfo*, char* error, size_t error_size);
void openfg_generator_plugin_destroy_instance(
    OpenFgGeneratorPluginInstance*);
OpenFgGeneratorPluginContext* openfg_generator_plugin_create_context(
    OpenFgGeneratorPluginInstance*,
    const OpenFgGeneratorPluginContextInfo*, char* error, size_t error_size);
void openfg_generator_plugin_destroy_context(
    OpenFgGeneratorPluginContext*);
int openfg_generator_plugin_export_fds(
    OpenFgGeneratorPluginContext*, OpenFgGeneratorPluginFds*,
    char* error, size_t error_size);
int openfg_generator_plugin_dispatch(
    OpenFgGeneratorPluginContext*, uint32_t total, int unsignaled,
    char* error, size_t error_size);
int openfg_generator_plugin_acquire(
    OpenFgGeneratorPluginContext*, int unsignaled,
    char* error, size_t error_size);
```

`OpenFgGeneratorPluginInfo` advertises `abi_version = 1`,
`min_multiplier`/`max_multiplier` (at least 2; OpenFG currently caps the
configured multiplier at 4) and `hdr` (must be 1 to receive half-float
contexts). `create_instance()` receives the GPU selector, optional shader
directory, cross-GPU flag, leak-instance flag and a log callback; the plugin
must use the callback rather than writing to stdout.

Selection:

```toml
# conf.toml
[openfg]
generator = "plugin:com.example.generator"
```

The layer keeps a plugin instance per application device and generator id,
creates a context per swapchain, and logs load errors. If the plugin is
missing, malformed or fails to initialize, `initializeState` reports the
error and the application presents its normal frames unchanged (passthrough)
rather than crashing. Generator plugin selection is not live-changeable;
generator remains a restart-only setting.

[`examples/example.generator/plugin.cpp`](../examples/example.generator/plugin.cpp)
is an MIT reference generator plugin wrapping the built-in flow backend and
showing the full ABI. CMake builds it as `libopenfg_example_generator.so`; the
same build can be wrapped by a different framework without changing the layer
or `openfg-scaler`. To try it, install the manifest plus that library as
`generators/example.generator/` and set `openfg.generator =
"plugin:example.generator"`.

## Third-party models and licences

OpenFG's MIT/public-weights rule applies to everything committed to this
repository and shipped with it. External plugins and model packages are
user-installed local data. Check the licence and provenance of any weights or
code you import:

- Do not extract or redistribute weights from a source-available project
  whose licence prohibits redistribution or derivative works. For example,
  `NODIX-TECH/MFG-SUPER-MOTION` is under PolyForm Strict 1.0.0 and some of its
  networks/upscalers are trained on game frames; OpenFG does not bundle,
  convert or copy its code, shaders or weights. An adapter for weights you
  have a separate right to use can be implemented as an independent plugin.
- Game captures and game-derived checkpoints stay out of the repository and
  public model packages, exactly as described in
  [`MODEL-CONTRACT.md`](MODEL-CONTRACT.md).
- Model packages imported into `~/.local/share/openfg/models` are separate
  from plugin folders; a plugin can read a path passed in `options_json.model`.

## Tests

- `openfg-plugin-test` (`tests/plugin_test.cpp`) covers manifest parsing,
  discovery, invalid ids/libraries/kinds and plugin config validation.
- `tools/test_openfg_config.py` covers Python plugin/model-package discovery
  and import, and plugin launch-argument construction.
- The example plugin is built in CI and can be exercised end-to-end with
  `openfg-scaler --headless --filter plugin:example.upscaler`.
- Third-party adapters are not downloaded or built by CI.
