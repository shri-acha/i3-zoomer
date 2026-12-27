{ pkgs ? import <nixpkgs> {} }:
pkgs.stdenv.mkDerivation {
  pname = "i3-zoomer";
  version = "0.4.0";
  src = ./.;
  buildInputs = with pkgs; [ libx11 libxrender libxi libxcomposite libxdamage libxfixes libxext libxrandr ];
  makeFlags = [ "PREFIX=$(out)" ];
  meta = with pkgs.lib; {
    description = "Full-screen live pinch-to-zoom for X11";
    license = licenses.mit;
    platforms = platforms.linux;
    mainProgram = "i3-zoomer";
  };
}
