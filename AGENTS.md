# Repository Guidelines

## Project Structure & Module Organization

DeepLux is a C++17 Qt machine-vision application. Core application entry points live in `src/app`, shared business logic and interfaces in `src/core`, and Qt UI code in `src/ui`. Runtime modules are organized as plugins under `src/plugins/<domain>/<PluginName>/`, usually with `CMakeLists.txt`, `metadata.json`, and `*Plugin.{h,cpp}` files. Unit tests are in `tests`, design notes and CLI references are in `docs`, reusable CMake helpers are in `cmake`, and local build/deploy helpers are in `scripts`.

## Build, Test, and Development Commands

Configure a local build with Qt and tests enabled:

```bash
cmake -S . -B build -DDEEPLUX_QT_PATH=/path/to/Qt/6.6.0/gcc_64 -DBUILD_TESTS=ON \
  -DONNXRUNTIME_DIR=/path/to/onnxruntime
```

Build everything:

```bash
cmake --build build -j$(nproc)
```

Local build speedup (optional; the default `cmake -S . -B build` configure stays compatible):

```bash
# Ninja + ccache — the same pair CI uses. Cuts rebuild time after header churn.
cmake -S . -B build -G Ninja -DBUILD_TESTS=ON \
  -DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache
# If a future change introduces precompiled headers and ccache reports macro/PCH mismatches:
#   ccache --set-config=sloppiness=pch_defines,time_macros
```

Run tests through CTest:

```bash
ctest --test-dir build --output-on-failure
```

测试分层（Phase 5 语义标签；数据基线 2026-12-22 实测）——按需运行，不必每次全量：

```bash
# 日常快速回归：跳过 ≥10s 慢测（-j24 实测 ~13s）
ctest --test-dir build -LE slow -j$(nproc) --output-on-failure
# 按领域精准回归
ctest --test-dir build -L agent -j$(nproc) --output-on-failure     # Agent 链路（48 项）
ctest --test-dir build -L engine -j$(nproc) --output-on-failure    # 引擎/流程（11 项）
ctest --test-dir build -L plugins -j$(nproc) --output-on-failure   # 插件机制/领域套件（12 项）
ctest --test-dir build -L gui -j$(nproc) --output-on-failure       # GUI 集成（13 项）
# 跳过本地真实模型 SAM 推理（~49s；不影响默认全量覆盖）
ctest --test-dir build -LE sam -j$(nproc) --output-on-failure
# 合并前全量回归
ctest --test-dir build -j$(nproc) --output-on-failure
```

标签语义：`fast` = <2s 且无 GUI/外部依赖（97 项）；`slow` = 实测 ≥10s（8 项）；`gui` =
GUI 集成套件 + ui_capture 截图门；`agent`/`engine`/`plugins`/`sam` = 领域族（可共存，如
test_samannotatordialog = sam+gui+slow）。已知慢测带 `COST`（实测秒数），`ctest -j` 冷缓存
优先调度慢测以最大化并行填充。新增测试：TEST_SOURCES 主循环按同规则自动打标签；独立
add_test 注册的路径需显式 `set_tests_properties(... LABELS ...)`。

Sync rebuilt plugin libraries into `~/.deeplux/plugins` when testing plugin loading:

```bash
cmake --build build --target sync-plugins
```

Windows（MSVC）的构建、插件同步、CTest 与 windeployqt 打包流程见
[docs/windows-build.md](docs/windows-build.md)。

Launch the app or CLI from the build output, for example `./build/bin/DeepLux --gui` or `./scripts/deeplux help`. OpenCV is required. Native SAM is enabled by default and requires the ONNX Runtime SDK; pass `-DDEEPLUX_NATIVE_SAM=OFF` to build without it. HymsonVision3D is enabled by default (`-DENABLE_HYMSON3D=ON`) and auto-discovered from `external/HymsonVision3D`, `../HymsonVision3D`, or `-DHYMSON3D_ROOT=<path>`; pass `-DENABLE_HYMSON3D=OFF` to build without it. Halcon Runtime and camera SDKs are optional.

## Coding Style & Naming Conventions

Use the repository `.clang-format`: LLVM base, 4 spaces, no tabs, 120-column limit, attached braces, C++17, sorted/regrouped includes. Format touched C++ files with `clang-format -i path/to/file.cpp`. Keep code inside the `DeepLux` namespace where existing modules do so. Use `PascalCase` for classes, `lowerCamelCase` for functions, and the existing `m_` prefix for member variables. Plugin classes and folders should match the local pattern, such as `FitLinePlugin`.

## Testing Guidelines

Tests use Qt Test and are registered in `tests/CMakeLists.txt`. Add new test files as `tests/test_<feature>.cpp`, add them to `TEST_SOURCES`, and define test cases as private slots named `testSomething`. Prefer focused coverage for core logic, serialization, plugin metadata, and UI view-model behavior. Run `ctest --test-dir build --output-on-failure` before submitting changes. New tests in `TEST_SOURCES` receive semantic labels (agent/engine/sam/gui/plugins/fast/slow) automatically via the registration loop — see "测试分层" above; standalone `add_test` paths need explicit labels.

## Commit & Pull Request Guidelines

History uses short prefixed commits such as `fix:`, `feat:`, `refactor:`, `chore:`, and `debug:`. Keep the prefix accurate and the subject specific; avoid leaving `WIP:` commits in final branches. Pull requests should include a concise summary, affected modules, test commands and results, linked issues when applicable, and screenshots or short recordings for visible UI changes. Call out new SDK, Qt, Halcon, or plugin deployment requirements.

## Security & Configuration Tips

Do not commit build outputs, local SDK paths, logs, API keys, or machine-specific settings. Keep generated binaries in ignored directories such as `build/`; keep user plugin state under `~/.deeplux/plugins`.
