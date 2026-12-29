{
  description = "fly — Pi core in C23 with a native Clay + SDL_GPU GUI";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs = { self, nixpkgs }:
    let
      systems = [ "x86_64-linux" "aarch64-linux" "x86_64-darwin" "aarch64-darwin" ];
      forAllSystems = f: nixpkgs.lib.genAttrs systems (system: f nixpkgs.legacyPackages.${system});
    in {
      packages = forAllSystems (pkgs: rec {
        fly = pkgs.stdenv.mkDerivation {
          pname = "fly";
          version = "0.1.0";
          src = self;
          nativeBuildInputs = [ pkgs.clang pkgs.gnumake ];
          enableParallelBuilding = false;
          buildPhase = ''
            runHook preBuild
            make build-only
            runHook postBuild
          '';
          installPhase = ''
            runHook preInstall
            install -Dm755 build/fly "$out/bin/fly"
            runHook postInstall
          '';
          meta = {
            description = "Headless fly coding agent";
            homepage = "https://github.com/pradeep-stellar/fly";
            mainProgram = "fly";
            platforms = systems;
          };
        };

        fly-gui = pkgs.stdenv.mkDerivation {
          pname = "fly-gui";
          version = "0.1.0";
          src = self;
          nativeBuildInputs = [ pkgs.clang pkgs.cmake pkgs.gnumake pkgs.pkg-config ]
            ++ pkgs.lib.optional pkgs.stdenv.hostPlatform.isLinux pkgs.autoPatchelfHook;
          buildInputs = pkgs.lib.optionals pkgs.stdenv.hostPlatform.isLinux (with pkgs; [
            libx11 libxext libxrandr libxcursor libxi libxfixes libxscrnsaver libxinerama
            wayland libxkbcommon libdecor
            libGL libgbm libdrm
            vulkan-loader dbus
          ]);
          enableParallelBuilding = false;
          buildPhase = ''
            runHook preBuild
            make gui
            runHook postBuild
          '';
          installPhase = ''
            runHook preInstall
            install -Dm755 build/fly-gui "$out/bin/fly-gui"
            mkdir -p "$out/vendor/fonts"
            cp vendor/fonts/* "$out/vendor/fonts/"
            runHook postInstall
          '';
          meta = {
            description = "fly graphical workspace";
            homepage = "https://github.com/pradeep-stellar/fly";
            mainProgram = "fly-gui";
            platforms = systems;
          };
        };

        default = fly;
      });

      apps = forAllSystems (pkgs: {
        default = {
          type = "app";
          program = "${self.packages.${pkgs.stdenv.hostPlatform.system}.fly}/bin/fly";
        };
        fly-gui = {
          type = "app";
          program = "${self.packages.${pkgs.stdenv.hostPlatform.system}.fly-gui}/bin/fly-gui";
        };
      });

      devShells = forAllSystems (pkgs: {
        default = pkgs.mkShell {
          packages = [ pkgs.clang pkgs.cmake pkgs.gnumake pkgs.pkg-config ]
            ++ pkgs.lib.optionals pkgs.stdenv.hostPlatform.isLinux (with pkgs; [
              libx11 libxext libxrandr libxcursor libxi libxfixes libxscrnsaver
              wayland libxkbcommon libGL libgbm libdrm vulkan-loader
            ]);
        };
      });
    };
}
