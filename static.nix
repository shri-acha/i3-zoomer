# Fully static (musl) build for GitHub releases: runs on any x86_64 Linux with X11.
{ pkgs ? import <nixpkgs> {} }:
let s = pkgs.pkgsStatic; in
s.stdenv.mkDerivation {
  pname = "izoom-static";
  version = "0.3.0";
  src = ./.;
  nativeBuildInputs = [ s.buildPackages.pkg-config ];
  buildInputs = with s; [ libx11 libxrender libxi libxcomposite libxdamage libxfixes libxext ];
  buildPhase = "$CC -O2 -Wall -Wextra -static -o izoom izoom.c $($PKG_CONFIG --static --libs x11 xrender xi xcomposite xdamage xfixes)";
  installPhase = "install -Dm755 izoom $out/bin/izoom";
}
