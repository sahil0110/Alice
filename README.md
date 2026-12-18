# Alice

**A Windows desktop assistant built with C++, Qt 6 and CMake.**

Alice brings AI chat, desktop tools, and Windows automation together in one application.

## Features

- **AI chat** — Use supported AI services such as ChatGPT, Claude and Gemini through embedded browser sessions.
- **Chat HUD** — Access a floating chat interface from your desktop.
- **Application profiles** — Create profiles for different applications and workflows.
- **Sequences** — Chain actions together and execute them in order.
- **Match Detect** — Trigger actions based on Windows window-flash events.
- **Package management** — Search, install, uninstall and update applications using Windows `winget`.
- **Windows integration** — System tray support, optional startup integration, themes and application settings.
- **History and logging** — Keep track of sessions, activity and application logs.

## Screenshots

*Screenshots coming soon.*

## Built with

- C++
- Qt 6 (including Qt WebEngine)
- CMake
- Windows API / Win32
- MSVC 2022

## Getting started

### Requirements

- Windows 10 or Windows 11 (64-bit)
- Visual Studio 2022 or Visual Studio Build Tools
- Desktop development with C++ workload and Windows SDK
- Qt 6 for MSVC 2022 64-bit
  - Qt Core
  - Qt Widgets
  - Qt Network
  - Qt WebEngineWidgets
- CMake 3.19 or newer
- Qt Creator (recommended, but optional)

The project has been developed using Qt 6.11.0 and MSVC 2022 x64.

### Build with Qt Creator

1. Install the required Qt version and MSVC components.
2. Open the repository's root `CMakeLists.txt` in Qt Creator.
3. Select the Desktop Qt MSVC 2022 64-bit kit.
4. Configure the project.
5. Select the **Release** configuration and build.

The root CMake project builds the main application and its startup helper components.

### Build from the command line

Open a Visual Studio 2022 Developer PowerShell in the repository directory:

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 `
  -DCMAKE_BUILD_TYPE=Release `
  -DCMAKE_PREFIX_PATH="C:/Qt/6.11.0/msvc2022_64"

cmake --build build --config Release
```

If Qt is installed somewhere else, change `CMAKE_PREFIX_PATH` to your Qt MSVC installation directory.

### Stage a portable Release ZIP

After building Release, run the CMake install step to create a complete staging directory. This runs Qt's generated deployment script and includes the launch helpers, Qt runtime files, WebEngine resources, third-party notices, GNU license texts, selected Qt SBOMs including SVG and translations, and a SHA-256 manifest. The package includes the Qt GPL Exception text and a prominent QtWebEngineProcess source offer.

```powershell
cmake --install build --config Release --prefix "$PWD\stage"
Compress-Archive -Path "$PWD\stage\bin\*" -DestinationPath "$PWD\Alice-Release.zip"
```

The staging and verification steps are automated by `deploy_release.ps1`: it defaults to the `build` directory configured above (or a single `Desktop_Qt_*Release` kit build under `build`), stages into `build\Alice-Release-Staging-<timestamp>`, refuses to overwrite an existing stage, and verifies the required licensing files and SBOMs before you create the ZIP.

The ZIP contains the staged application files at its root. Before publishing, check `stage\bin\licenses\`, `stage\bin\THIRD_PARTY_NOTICES.md`, `stage\bin\QtWebEngineProcess-SOURCE-OFFER.txt`, and `stage\bin\SHA256SUMS.txt`. The manifest excludes itself and is not a digital signature. The exact Qt runtime files depend on the selected Qt kit and deployment output.

## Project structure

| Directory / files | Purpose |
|---|---|
| `AliceLoader/` | Windows logon helper |
| `AliceService/` | Windows startup service |
| `mainwindow*.cpp` / `.h` | Main application and feature implementations |
| `webbrowser.cpp` | Embedded browser functionality |
| `aibridge.cpp` | AI website integration |
| `commands.cpp` | Commands and package-management functionality |
| `CMakeLists.txt` | Build configuration |
| `Alice.manifest*` | Windows application manifest |
| `Alice.ico` / `Alice.rc` | Application icon and Windows resources |

## Runtime data

Alice stores its application data in the current Windows user's AppData directory.

This includes settings, profiles, sequences, history, logs, sessions and persistent browser data.

This data is separate from the source code and is not included in this repository. Browser data may contain signed-in website sessions, so don't publish your personal AppData folder.

## Notes

- Windows `winget` is required for package-management features.
- Alice's embedded AI browser sessions do not require a separate Chrome or Opera extension.
- The startup helper executables are built as part of the project.

## Contributing

Contributions, improvements, bug reports and suggestions are welcome.

Feel free to fork the project, experiment with it, modify it or build on top of it.

## Author

**Jaskaran Singh Ahluwalia**

GitHub: [@sahil0110](https://github.com/sahil0110)