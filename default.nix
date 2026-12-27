{ pkgs ? import <nixpkgs> {} }:
pkgs.stdenv.mkDerivation {
  pname = "izoom";
  version = "0.1";
  src = ./.;
  buildInputs = with pkgs; [ libx11 libxrender libxi libxcomposite libxdamage libxfixes libxext ];
  buildPhase = "$CC -O2 -Wall -Wextra -o izoom izoom.c -lX11 -lXrender -lXi -lXcomposite -lXdamage -lXfixes";
  installPhase = "install -Dm755 izoom $out/bin/izoom; install -Dm755 izoom-toggle $out/bin/izoom-toggle";
}
