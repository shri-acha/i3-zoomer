# Fully static (musl) build for GitHub releases: runs on any x86_64 Linux with X11.
{ pkgs ? import <nixpkgs> {} }:
let s = pkgs.pkgsStatic; in
s.stdenv.mkDerivation {
  pname = "i3-zoomer-static";
  version = "0.4.0";
  src = ./.;
  nativeBuildInputs = [ s.buildPackages.pkg-config ];
  buildInputs = with s; [ libx11 libxrender libxi libxcomposite libxdamage libxfixes libxext libxrandr ];
  buildPhase = "$CC -O2 -Wall -Wextra -static -o i3-zoomer i3-zoomer.c $($PKG_CONFIG --static --libs x11 xrender xi xcomposite xdamage xfixes xrandr) -lm";
  installPhase = "install -Dm755 i3-zoomer $out/bin/i3-zoomer";
}
