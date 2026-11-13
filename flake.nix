{
  description = "oxwc - a dynamic Wayland compositor configured in Lua";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
  };

  outputs = {
    self,
    nixpkgs,
  }: let
    systems = ["x86_64-linux" "aarch64-linux"];
    forAllSystems = fn: nixpkgs.lib.genAttrs systems (system: fn nixpkgs.legacyPackages.${system});
    runtimeDeps = pkgs: with pkgs; [
      wayland
      libxkbcommon
      libdrm
      libGL
      libinput
      udev
      libgbm
      seatd
      xorg.libxcb
      xorg.libXcursor
      cairo
      pango
    ];
  in {
    devShells = forAllSystems (pkgs: {
      default = pkgs.mkShell {
        nativeBuildInputs = with pkgs; [
          gcc
          muon
          samurai
          meson
          ninja
          pkg-config
          wayland-scanner
          gdb
        ];

        buildInputs = (runtimeDeps pkgs) ++ (with pkgs; [
          wayland-protocols
          xwayland
          freetype
        ]);

        shellHook = ''
          echo "oxwc development environment"
          echo ""
          echo "  muon setup -Dmuon.pkgconfig=exec build                              - configure once"
          echo "  samu -C build                                                       - build"
          echo "  muon setup -Dmuon.pkgconfig=exec -Db_sanitize=address build-asan    - sanitizer build"
          echo "  meson setup build && ninja -C build                                 - the same with meson"
        '';
      };
    });

    packages = forAllSystems (pkgs: {
      default = pkgs.stdenv.mkDerivation {
        pname = "oxwc";
        version = "0.1.0";
        src = ./.;

        nativeBuildInputs = with pkgs; [
          muon
          samurai
          pkg-config
          wayland-scanner
        ];

        buildInputs = runtimeDeps pkgs;

        configurePhase = ''
          runHook preConfigure
          muon setup -Dmuon.pkgconfig=exec -Dprefix=$out -Dbuildtype=release build
          runHook postConfigure
        '';

        buildPhase = ''
          runHook preBuild
          samu -C build
          runHook postBuild
        '';

        installPhase = ''
          runHook preInstall
          muon -C build install
          runHook postInstall
        '';

        meta = with pkgs.lib; {
          description = "A dynamic Wayland compositor configured in Lua";
          license = licenses.gpl3Only;
          platforms = platforms.linux;
          mainProgram = "oxwc";
        };
      };
    });
  };
}
