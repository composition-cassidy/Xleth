# Dev shell for XLETH on NixOS / nix.   nix-shell   (then)   ./build.sh all && ./build.sh run
{ pkgs ? import <nixpkgs> {} }:
let
  inherit (pkgs) lib;
  sources = import ./nix/sources.nix { inherit pkgs; };
  # Opened with dlopen(), by JUCE, by DXVK or by hosted plugins (JUCE, DPF, ... editors).
  runtimeLibs = with pkgs; [
    alsa-lib freetype fontconfig libGL vulkan-loader curl
    libx11 libxext libxinerama libxrandr libxcursor libxrender libxcomposite libxfixes libxi libxcb
    libxkbcommon pipewire.jack stdenv.cc.cc.lib dxvk_2 sdl3
  ];
in pkgs.mkShell {
  # electron: nixpkgs' maintained release. The npm one is a generic Linux binary that
  # does not start on NixOS, and its pinned 41.x no longer gets security fixes.
  nativeBuildInputs = with pkgs; [ cmake ninja pkg-config python3 nodejs electron ffmpeg_7 ccache ];
  buildInputs = with pkgs; [ ffmpeg_7 dxvk_2 nlohmann_json utf8proc libjack2 ] ++ runtimeLibs;

  LD_LIBRARY_PATH = lib.makeLibraryPath runtimeLibs;
  XLETH_RPATH = lib.makeLibraryPath (runtimeLibs ++ [ pkgs.ffmpeg_7 pkgs.utf8proc ]);
  XLETH_NODE_INCLUDE = "${pkgs.nodejs}/include/node";
  XLETH_ELECTRON = "${pkgs.electron}/bin/electron";
  ELECTRON_OVERRIDE_DIST_PATH = "${pkgs.electron}/bin";   # what the npm package "electron" starts
  XLETH_CMAKE_SOURCES = sources.cmakeFlags;

  DXVK_LOG_LEVEL = "warn";
  DXVK_LOG_PATH = "none";   # else every program drops a log file where it is started

  XLETH_NIX_SHELL = "1";   # tells build.sh it is already in here

  # npm must not download prebuilt binaries: Electron and node come from nix.
  ELECTRON_SKIP_BINARY_DOWNLOAD = "1";
  PLAYWRIGHT_SKIP_BROWSER_DOWNLOAD = "1";
}
