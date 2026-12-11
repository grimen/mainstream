{
  description = ''
    mainstream CPU userspace: cmake, GStreamer (incl. h264parse/x264enc/mp4mux/matroskamux), yaml-cpp, libva, rdkafka, hiredis, redis-server, rabbitmq-c, mosquitto, cJSON.
    System-wide (no Nix): sudo scripts/install-cpu-deps.sh
    HIP/host MIGraphX stay on /opt/rocm. Optional Nix ORT+MIGraphX EP:
      nix develop .#ort-mgx
      nix build .#onnxruntime-migraphx   # hours; not in default shell
  '';

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs =
    { self, nixpkgs }:
    let
      inherit (nixpkgs) lib;
      systems = [
        "x86_64-linux"
        "aarch64-linux"
        "x86_64-darwin"
        "aarch64-darwin"
      ];
      forAllSystems = lib.genAttrs systems;
      pkgsFor =
        system:
        import nixpkgs {
          inherit system;
          config.allowUnfree = true;
        };
      gstPkgs =
        pkgs:
        let
          gst = pkgs.gst_all_1;
        in
        [
          gst.gstreamer
          gst.gst-plugins-base
          gst.gst-plugins-good
          gst.gst-plugins-bad
          gst.gst-plugins-ugly
          gst.gst-libav
          gst.gst-rtsp-server
        ];
      gstPluginPath = pkgs: lib.makeSearchPathOutput "lib" "lib/gstreamer-1.0" (gstPkgs pkgs);
      cpuPkgs =
        pkgs:
        [
          pkgs.cmake
          pkgs.ninja
          pkgs.pkg-config
          pkgs.gcc
          pkgs.gnumake
          pkgs.python3
          pkgs.python3Packages.pygobject3
          pkgs.python3Packages.numpy
          pkgs.python3Packages.pyyaml
          pkgs.python3Packages.setuptools
          pkgs.binutils
          pkgs.ffmpeg
          pkgs.just
          pkgs.git
          pkgs.clang-tools
          pkgs.ruff
          pkgs.shellcheck
          pkgs.nixfmt-rfc-style
          pkgs.statix
          pkgs.cmake-format
          pkgs.glib
          pkgs.libsysprof-capture
          pkgs.openssl
          pkgs.pcre2
          pkgs.libunwind
          pkgs.elfutils
          pkgs.util-linux
          pkgs.orc
          pkgs.yaml-cpp
          pkgs.libjpeg_turbo
          pkgs.libtiff
          pkgs.libva
          pkgs.libdrm
          pkgs.rdkafka
          pkgs.hiredis
          pkgs.redis
          pkgs.rabbitmq-c
          pkgs.mosquitto
          pkgs.cjson
        ]
        ++ gstPkgs pkgs;
      hostGpuHook = pkgs: ''
        export GST_PLUGIN_SYSTEM_PATH_1_0="${gstPluginPath pkgs}"
        if [ -d /opt/rocm ]; then
          export ROCM_PATH=/opt/rocm
          export HIP_PATH="''${HIP_PATH:-/opt/rocm}"
          export PATH="$ROCM_PATH/bin:$PATH"
          export LD_LIBRARY_PATH="$ROCM_PATH/lib''${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
        fi
        if [ -d /usr/lib/dri ]; then
          export LIBVA_DRIVERS_PATH="''${LIBVA_DRIVERS_PATH:-/usr/lib/dri}"
        fi
      '';
      # nixpkgs onnxruntime with rocmSupport → cmake onnxruntime_USE_MIGRAPHX.
      # Nix ROCm userspace, not host /opt/rocm. First build is hours.
      onnxruntimeMigraphx = pkgs: pkgs.onnxruntime.override { rocmSupport = true; };
    in
    {
      packages = forAllSystems (
        system:
        let
          pkgs = pkgsFor system;
        in
        {
          onnxruntime-cpu = pkgs.onnxruntime;
        }
        // lib.optionalAttrs pkgs.stdenv.hostPlatform.isLinux {
          onnxruntime-migraphx = onnxruntimeMigraphx pkgs;
        }
      );

      devShells = forAllSystems (
        system:
        let
          pkgs = pkgsFor system;
        in
        {
          default = pkgs.mkShell {
            name = "mainstream";
            packages = cpuPkgs pkgs;
            shellHook = hostGpuHook pkgs;
          };
        }
        // lib.optionalAttrs pkgs.stdenv.hostPlatform.isLinux {
          ort-mgx = pkgs.mkShell {
            name = "mainstream-ort-mgx";
            packages = cpuPkgs pkgs ++ [ (onnxruntimeMigraphx pkgs) ];
            shellHook = (hostGpuHook pkgs) + ''
              echo "ORT+MIGraphX from Nix (not host /opt/rocm). First realize is a long compile."
            '';
          };
        }
      );

      # Pure CPU evaluation: pkg-config + gst-inspect. No /dev/kfd (HIP stays host).
      checks = forAllSystems (
        system:
        let
          pkgs = pkgsFor system;
        in
        {
          cpu-deps =
            pkgs.runCommand "mainstream-cpu-deps"
              {
                nativeBuildInputs = cpuPkgs pkgs;
                GST_PLUGIN_SYSTEM_PATH_1_0 = gstPluginPath pkgs;
              }
              ''
                export HOME="$TMPDIR"
                pkg-config --exists gstreamer-1.0 \
                  gstreamer-base-1.0 gstreamer-video-1.0 \
                  gstreamer-app-1.0 gstreamer-check-1.0 \
                  glib-2.0 yaml-cpp libturbojpeg libtiff-4 libva libva-drm libdrm
                command -v clang-format >/dev/null
                command -v ruff >/dev/null
                command -v shellcheck >/dev/null
                command -v nixfmt >/dev/null
                command -v statix >/dev/null
                command -v cmake-format >/dev/null
                command -v clang-tidy >/dev/null
                pkg-config --exists rdkafka hiredis librabbitmq libmosquitto libcjson
                printf '#include <mosquitto.h>\nint main(void) { return 0; }\n' | cc -x c -fsyntax-only -
                command -v redis-server >/dev/null
                gst-inspect-1.0 h264parse >/dev/null
                gst-inspect-1.0 x264enc >/dev/null
                gst-inspect-1.0 mp4mux >/dev/null
                gst-inspect-1.0 matroskamux >/dev/null
                gst-inspect-1.0 filesrc >/dev/null
                gst-inspect-1.0 videotestsrc >/dev/null
                gst-inspect-1.0 avdec_h264 >/dev/null
                gst-inspect-1.0 avenc_mpeg4 >/dev/null
                echo cpu-deps ok > "$out"
              '';
        }
      );
    };
}
