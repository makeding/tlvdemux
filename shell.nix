{ pkgs ? import <nixpkgs> { } }:

pkgs.mkShell {
  # SDK selection belongs to this shell, not an enclosing nix-shell.
  preHook = ''
    unset NIX_APPLE_SDK_VERSION
  '';
  nativeBuildInputs = with pkgs; [
    cmake
    emscripten
    ffmpeg
    git
    ninja
    nodejs
    pkg-config
    zlib
    zlib.static
  ];
}
