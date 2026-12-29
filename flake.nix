{
  description = "A C library that renders like the PlayStation GPU";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  # Sources the conformance recorder reads (tools/conformance-record,
  # pins.sh, programs.txt): fetched, never vendored.
  #   ps1-tests: the pin, for the console's dumps and logs, ps1-tests'
  #     licence and the GTE cases (MIT)
  #   ps1-tests-REV: the commit each program is recorded from, the one its
  #     dump or log was committed with (programs.txt); every input named
  #     ps1-tests-* is passed to the recorder
  #   psn00bsdk: the SDK version ps1-tests is built with, for its debug
  #     font and licence (MPL-2.0)
  inputs.ps1-tests = {
    url = "github:JaCzekanski/ps1-tests/f727802fead11f1daa7549285548392ef87749cb";
    flake = false;
  };
  # triangle
  inputs.ps1-tests-78ab568 = {
    url = "github:JaCzekanski/ps1-tests/78ab568408bacfad61eab6a487235be2d0a8c149";
    flake = false;
  };
  # quad
  inputs.ps1-tests-603a536 = {
    url = "github:JaCzekanski/ps1-tests/603a53630e20d787b1dc2380b34fa7a391189d6e";
    flake = false;
  };
  # lines
  inputs.ps1-tests-d1a63ee = {
    url = "github:JaCzekanski/ps1-tests/d1a63eec6a0cbcefa6bb22c2500907e6281f6eee";
    flake = false;
  };
  # rectangles
  inputs.ps1-tests-86a6f3c = {
    url = "github:JaCzekanski/ps1-tests/86a6f3c4b107277d3a1e9f094e4849d7593b68df";
    flake = false;
  };
  # transparency
  inputs.ps1-tests-da6b472 = {
    url = "github:JaCzekanski/ps1-tests/da6b472d023df0ce4dd2c3a71b5c1d7a1bef50b7";
    flake = false;
  };
  # uv-interpolation
  inputs.ps1-tests-eb10e45 = {
    url = "github:JaCzekanski/ps1-tests/eb10e4577ad58d87e1ca4f51d19cb7eb1926bf44";
    flake = false;
  };
  # clipping
  inputs.ps1-tests-5031fcb = {
    url = "github:JaCzekanski/ps1-tests/5031fcb40747075b43f2c6253dc87be33df09ad6";
    flake = false;
  };
  # texture-flip
  inputs.ps1-tests-7adb9f0 = {
    url = "github:JaCzekanski/ps1-tests/7adb9f019ff4da2a32959f0e0ecd31fc66a223ed";
    flake = false;
  };
  # texture-overflow
  inputs.ps1-tests-b0a94a8 = {
    url = "github:JaCzekanski/ps1-tests/b0a94a82a138a215617527496385ed1b5ffc4ab5";
    flake = false;
  };
  # clut-cache
  inputs.ps1-tests-5f73d61 = {
    url = "github:JaCzekanski/ps1-tests/5f73d61b27a8d51269b54dde1c456d2d2f7dc865";
    flake = false;
  };
  # vram-to-vram-overlap
  inputs.ps1-tests-93568c5 = {
    url = "github:JaCzekanski/ps1-tests/93568c5589e58b1fe442c854728324994bd30426";
    flake = false;
  };
  # mask-bit
  inputs.ps1-tests-79dfb13 = {
    url = "github:JaCzekanski/ps1-tests/79dfb131b5c3694a75cbecb64a7b8f2ef29a9ef9";
    flake = false;
  };
  # mask-bit, its words compared
  inputs.ps1-tests-d190785 = {
    url = "github:JaCzekanski/ps1-tests/d190785c9d3c6eba8c956b926ab6da4c2f14fd88";
    flake = false;
  };
  # gp0-e1
  inputs.ps1-tests-42352ae = {
    url = "github:JaCzekanski/ps1-tests/42352ae717a55a50bc1cd581946fab8ff95b0441";
    flake = false;
  };
  inputs.psn00bsdk = {
    url = "github:Lameguy64/PSn00bSDK/b0659ad85b7aa6e74d2c3eac29281636a0c2bc5e";
    flake = false;
  };
  # The reference for differential fuzzing (tools/fuzz-diff, pin.sh): its
  # psyq/gpu.c is compiled at build time, never vendored (MIT).
  inputs.psxstack = {
    url = "github:gascarcella/psxstack/40071978ec43f76757a5e7fc5c89ee680bccd3bb";
    flake = false;
  };
  # The ABI baseline (checks.abi and checks.old-binary; docs/testing.md,
  # "ABI checks"): the public release later ones are compared with, v0.9.4.
  # The commit here is the one place that names it.
  inputs.abi-baseline = {
    url = "github:jardarton/jitterbug/1dece7b65f94fe2fa6fd73a5aa2e3e856af56512";
    flake = false;
  };
  # A second one, until 1.0.0 replaces both: v0.10.0.
  inputs.abi-baseline-2 = {
    url = "github:jardarton/jitterbug/03f806b4654230bcf8a283873f8b88dc81569825";
    flake = false;
  };

  outputs =
    inputs@{
      self,
      nixpkgs,
      ps1-tests,
      psn00bsdk,
      psxstack,
      abi-baseline,
      abi-baseline-2,
      ...
    }:
    let
      inherit (nixpkgs) lib;
      # The ps1-tests commits the programs are recorded from, as REV=DIR
      # for record.sh.
      programSources = lib.mapAttrsToList (_: i: "${i.rev}=${i}") (
        lib.filterAttrs (n: _: lib.hasPrefix "ps1-tests-" n) inputs
      );
      # aarch64-darwin is macOS on Apple silicon: the library natively, its
      # Vulkan backend on MoltenVK (hasLavapipe and darwinVk, below, for
      # what differs there).
      supportedSystems = [
        "x86_64-linux"
        "aarch64-linux"
        "aarch64-darwin"
      ];
      forAllSystems = f: lib.genAttrs supportedSystems (system: f nixpkgs.legacyPackages.${system});

      # The version lives in the public header.
      version =
        let
          header = builtins.readFile ./include/jitterbug.h;
          part = name: builtins.head (builtins.match ".*#define JB_VERSION_${name} ([0-9]+).*" header);
        in
        "${part "MAJOR"}.${part "MINOR"}.${part "PATCH"}";

      # The sources the builds see (only git-tracked files reach the flake),
      # without the pages' browser tests: only browserCheck runs those, so an
      # edit to one rebuilds none of these builds.
      src = lib.fileset.toSource {
        root = ./.;
        fileset = lib.fileset.difference (lib.fileset.unions [
          ./CMakeLists.txt
          ./LICENSE
          ./cmake
          ./docs/images
          ./examples
          ./include
          ./src
          ./tests
          ./third_party
          ./tools
        ]) browserTests;
      };
      browserTests = lib.fileset.unions [
        ./examples/afterglow/check-player.cjs
        ./examples/afterglow/web/check-browser.cjs
        ./examples/demo/web/check-browser.mjs
        ./examples/first-light/web/check-browser.mjs
      ];

      # The Vulkan backend is built everywhere, against nixpkgs' loader.
      # Where the checks that need no GPU also run its tests: Linux, on
      # Mesa's lavapipe with Khronos' validation layer. On macOS there is
      # no software Vulkan driver: those checks build the backend and run
      # only its tests that need no device (exports, libdeps, no loader),
      # and the checks that need the Mac's GPU (darwinVk: Metal, through
      # MoltenVK) run the rest.
      hasLavapipe = pkgs: pkgs.stdenv.hostPlatform.isLinux;
      # The Vulkan loader the flake's builds open (JB_VULKAN_LOADER_DEFAULT:
      # in the store, it is on no library path).
      vulkanLoader =
        pkgs:
        if pkgs.stdenv.hostPlatform.isDarwin then
          "${pkgs.vulkan-loader}/lib/libvulkan.1.dylib"
        else
          "${pkgs.vulkan-loader}/lib/libvulkan.so.1";
      # A build's Vulkan inputs and CMake flags: the backend, its tests on
      # lavapipe (JB_VK_TEST_SUITE suite, unless null; hasLavapipe) and
      # the loader.
      vulkanBuild =
        pkgs:
        {
          suite ? null,
        }:
        let
          tests = suite != null && hasLavapipe pkgs;
        in
        {
          nativeBuildInputs = [ pkgs.glslang ];
          buildInputs = [
            pkgs.vulkan-headers
            pkgs.vulkan-loader
          ];
          nativeCheckInputs = lib.optionals tests [ pkgs.vulkan-validation-layers ];
          cmakeFlags = [
            (lib.cmakeFeature "JB_VULKAN" "ON")
          ]
          ++ lib.optionals tests [
            (lib.cmakeFeature "JB_VK_TEST_SUITE" suite)
            (lib.cmakeFeature "JB_LAVAPIPE_ICD" (lavapipeIcd pkgs))
            (lib.cmakeFeature "JB_VK_LAYER_PATH" (validationLayers pkgs))
          ]
          ++ [
            (lib.cmakeFeature "JB_VULKAN_LOADER_DEFAULT" (vulkanLoader pkgs))
          ];
        };

      # Where the conformance recorder runs (tools/conformance-record): Linux.
      # It maps the console's I/O page at its own address, 1F801000h
      # (src/mmio.c), which on macOS is inside the 4 GiB __PAGEZERO every
      # arm64 program has. Elsewhere the builds test the ten programs
      # whose lists are checked in, without the three fetched-only ones
      # (fetchedLists is empty), and conformance-record and fuzz-diff,
      # which read the recording, are left out.
      hasRecorder = pkgs: pkgs.stdenv.hostPlatform.isLinux;
      # JB_CONFORMANCE_FETCHED: the recording (conformanceLists), or none.
      fetchedLists = pkgs: lib.optionalString (hasRecorder pkgs) "${conformanceLists pkgs}";

      # Mesa's software Vulkan driver, for tests without a GPU.
      lavapipeIcd =
        pkgs: "${pkgs.mesa}/share/vulkan/icd.d/lvp_icd.${pkgs.stdenv.hostPlatform.uname.processor}.json";
      # Khronos' validation layer, which the Vulkan tests run with
      # (tests/CMakeLists.txt), as the directory of its manifest.
      validationLayers = pkgs: "${pkgs.vulkan-validation-layers}/share/vulkan/explicit_layer.d";

      # No test may re-bless the seed scenes (docs/testing.md, "Seed traces
      # and re-blessing"): none runs rebless.sh, and the one that passes
      # --bless
      # (seed_bless_source) checks that the replayer refuses to write into
      # tests/seed. Run in each build's test directory, with jq.
      noRebless = ''
        ctest --show-only=json-v1 \
          | jq -e '[.tests[] | select(.name != "seed_bless_source")
                     | select(any(.command[]; test("rebless\\.sh|^--bless$|^--record-scale$")))
                     | .name]
                   | if length == 0 then true else error("tests that re-bless: \(.)") end'
      '';

      # The sanitized builds' compiler: clang, on macOS LLVM 22's. LLVM 21's
      # AddressSanitizer runtime (nixpkgs' clang) hangs every program as it
      # starts on macOS 27: its shadow memory set-up walks dyld's shared
      # cache, which allocates (_Block_copy), and the allocation waits on
      # the very initialisation that made it.
      sanitizeStdenv =
        pkgs: if pkgs.stdenv.hostPlatform.isDarwin then pkgs.llvmPackages_22.stdenv else pkgs.clangStdenv;

      # The library, built and tested. `nix flake check` builds it with each
      # compiler, with the sanitizers (docs/determinism.md, "Where it is
      # checked"), and as a shared library.
      jitterbug =
        pkgs:
        {
          stdenv ? pkgs.clangStdenv,
          sanitize ? false,
          shared ? false,
          vkSuite ? "FULL",
          # The checks of the demo's geometry and the long determinism runs,
          # which one native build and one web build do for all.
          full ? true,
          # Compiler flags beside CMake's.
          cflags ? "",
        }:
        let
          # The Vulkan backend's shaders are compiled to SPIR-V as it
          # builds (glslang).
          vulkan = vulkanBuild pkgs { suite = vkSuite; };
        in
        stdenv.mkDerivation {
          pname = "jitterbug" + lib.optionalString sanitize "-sanitize" + lib.optionalString shared "-shared";
          inherit version src;
          env = lib.optionalAttrs (cflags != "") { NIX_CFLAGS_COMPILE = cflags; };
          nativeBuildInputs = [
            pkgs.cmake
            pkgs.ninja
            # jitterbug.pc is checked as it is installed.
            pkgs.validatePkgConfig
          ]
          ++ vulkan.nativeBuildInputs
          # On macOS, jb-view's JSON tests (python3), the UTF-8 file name
          # among them (jb_view_show_bytes), in the checks hosted CI runs;
          # on Linux checks.jb-view runs them.
          ++ lib.optionals pkgs.stdenv.hostPlatform.isDarwin [ pkgs.python3 ];
          buildInputs = vulkan.buildInputs ++ [
            # The examples' windows (built, not run, by the checks).
            pkgs.sdl3
          ];
          cmakeFlags = [
            (lib.cmakeBool "JB_WERROR" true)
            (lib.cmakeBool "JB_SANITIZE" sanitize)
            # The file loaders' libFuzzer target and its short run, with the
            # sanitizers (clang; tests/CMakeLists.txt, "Files and converters").
            (lib.cmakeBool "JB_LIBFUZZER" sanitize)
            (lib.cmakeBool "JB_DEMO_GEOM_TESTS" full)
            (lib.cmakeBool "JB_DETERMINISM_SHORT" (!full))
            (lib.cmakeBool "BUILD_SHARED_LIBS" shared)
            (lib.cmakeBool "JB_TESTS" true)
            (lib.cmakeBool "JB_EXAMPLES" true)
            # jb-bench, for its --check (no timing in a check).
            (lib.cmakeBool "JB_TOOLS" true)
          ]
          # The Vulkan backend and its tests on lavapipe; the loader, for
          # programs that link jitterbug_vk (vulkanBuild).
          ++ vulkan.cmakeFlags
          # The conformance programs not in the repository (tests/conformance).
          ++ lib.optionals (hasRecorder pkgs) [
            (lib.cmakeFeature "JB_CONFORMANCE_FETCHED" (fetchedLists pkgs))
          ]
          ++ [
            # A probe_pty_* test without a pseudo-terminal fails here
            # rather than being skipped (the sandbox has one).
            (lib.cmakeBool "JB_REQUIRE_PTY" true)
          ];
          # The sanitizers and _FORTIFY_SOURCE don't mix.
          hardeningDisable = lib.optionals sanitize [ "all" ];
          # A sanitized build is not installable (CMakeLists.txt, "The
          # install"): the check is that the install refuses it.
          ${if sanitize then "installPhase" else null} = ''
            runHook preInstall
            # The whole install and each tool's directory alone fail with
            # the message, and copy nothing: not into a fresh staging
            # prefix, nor into $out (where cmakeFlags' absolute
            # directories point).
            stage=$TMPDIR/stage
            mkdir $stage
            for dir in . tools/jb-tex tools/jb-mesh tools/jb-bench tools/jb-view; do
              if cmake --install $dir --prefix $stage > install.log 2>&1; then
                cat install.log; echo "a JB_SANITIZE=ON build installed ($dir)"; exit 1
              fi
              grep -q "a JB_SANITIZE=ON build is for running" install.log ||
                { cat install.log; exit 1; }
              [ -z "$(ls -A $stage)" ] && [ ! -e $out ] ||
                { echo "the install of $dir copied files"; ls -R $stage; exit 1; }
            done
            mkdir -p $out
            cp Testing/Temporary/LastTest.log $out/
            runHook postInstall
          '';
          doCheck = true;
          # The Vulkan tests run with the validation layer (JB_VK_LAYER_PATH).
          nativeCheckInputs = [ pkgs.jq ] ++ vulkan.nativeCheckInputs;
          # lavapipe wants somewhere to keep its shader cache.
          preCheck = ''
            export HOME=$TMPDIR
            ${noRebless}
          '';
          meta = {
            description = "A C library that renders like the PlayStation GPU";
            license = lib.licenses.zlib;
            platforms = supportedSystems;
          };
        };

      # The emscripten build (docs/design.md, "Design choices for 0.1": the
      # browser is a first-class target), single-threaded unless threads is
      # true. Emscripten needs a
      # writable cache of its compiled system libraries; the store's copy is
      # read-only, so each
      # build starts from a writable copy of it in $TMPDIR (its prebuilt
      # libraries are reused, and what is missing for these flags, such as
      # the optimised libc, is compiled there, offline). JB_VULKAN=ON builds
      # jitterbug_vk as the WebAssembly stub (CMakeLists.txt), which the
      # tests' api_backend_stub runs.
      #   tests = true:  the library, its tests and the examples (first-light,
      #                  the demo and Afterglow, their pages' modules too),
      #                  run under Node by ctest (checks.wasm)
      #   tests = false: the examples' web pages, ready to serve, each in a
      #                  directory of its name under examples/
      #                  (packages.first-light-web, packages.demo-web and
      #                  packages.afterglow-web each take theirs)
      #   simd:          WebAssembly SIMD (JB_WASM_SIMD, the default); false
      #                  builds the fallback without it (checks.wasm-nosimd)
      #   threads:       WebAssembly threads (JB_WASM_THREADS): the tests
      #                  with them under Node, the multi-threaded ones
      #                  among them (checks.wasm-threads), or the
      #                  pages' threaded modules, PAGE-threads.js and .wasm
      #                  alone, for webPage to put beside the
      #                  single-threaded ones
      # Pre-warmed Emscripten system-library cache for Release builds (single-
      # threaded and -pthread, C and C++, Node and web): depends only on
      # pkgs.emscripten (not src), so it builds once into /nix/store and is
      # reused across every wasm, web-page and package build.
      emscriptenCache =
        pkgs:
        pkgs.runCommand "jitterbug-emscripten-cache"
          {
            nativeBuildInputs = [ pkgs.emscripten ];
          }
          ''
            export HOME=$TMPDIR
            export EM_CACHE=$out
            export EMCC_CORES=$NIX_BUILD_CORES
            cp -r ${pkgs.emscripten}/share/emscripten/cache $out
            chmod -R u+w $out
            cat > $TMPDIR/main.c <<'EOF'
            #include <math.h>
            #include <stdio.h>
            #include <stdlib.h>
            int main(void) {
                volatile float x = 2.0f;
                void *p = malloc(64);
                printf("%f %p\n", sqrtf(x), p);
                free(p);
                return 0;
            }
            EOF
            cat > $TMPDIR/main.cpp <<'EOF'
            #include <cstdio>
            int main() {
                int *p = new int(42);
                std::printf("%d\n", *p);
                delete p;
                return 0;
            }
            EOF
            # Single-threaded Release (Node + web + C++)
            emcc -O3 -msimd128 $TMPDIR/main.c -sNODERAWFS=1 -sEXIT_RUNTIME=1 \
              -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=4GB -sSTACK_SIZE=8MB -o $TMPDIR/a.js
            emcc -O3 $TMPDIR/main.c -sMODULARIZE=1 -sENVIRONMENT=web,node \
              -sALLOW_MEMORY_GROWTH=1 -sFILESYSTEM=0 -o $TMPDIR/b.js
            em++ -O3 -std=c++11 $TMPDIR/main.cpp -sNODERAWFS=1 -sEXIT_RUNTIME=1 \
              -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=4GB -sSTACK_SIZE=8MB -o $TMPDIR/c.js
            # Threaded Release (Node + web + C++)
            emcc -O3 -msimd128 -pthread $TMPDIR/main.c -sNODERAWFS=1 -sEXIT_RUNTIME=1 \
              -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=4GB -sSTACK_SIZE=8MB \
              -sPTHREAD_POOL_SIZE=16 -sPTHREAD_POOL_SIZE_STRICT=2 -Wno-pthreads-mem-growth \
              -o $TMPDIR/d.js
            emcc -O3 -msimd128 -pthread $TMPDIR/main.c -sMODULARIZE=1 -sENVIRONMENT=web,node \
              -sALLOW_MEMORY_GROWTH=1 -sFILESYSTEM=0 \
              -sPTHREAD_POOL_SIZE=4 -sPTHREAD_POOL_SIZE_STRICT=2 -Wno-pthreads-mem-growth \
              -o $TMPDIR/e.js
            em++ -O3 -std=c++11 -pthread $TMPDIR/main.cpp -sNODERAWFS=1 -sEXIT_RUNTIME=1 \
              -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=4GB -sSTACK_SIZE=8MB \
              -sPTHREAD_POOL_SIZE=16 -sPTHREAD_POOL_SIZE_STRICT=2 -Wno-pthreads-mem-growth \
              -o $TMPDIR/f.js
            rm -f $out/cache.lock
          '';

      wasm =
        pkgs:
        {
          tests,
          simd ? true,
          threads ? false,
        }:
        let
          # A page's module is PAGE.js, or PAGE-threads.js with threads.
          suffix = lib.optionalString threads "-threads";
        in
        pkgs.stdenv.mkDerivation {
          pname =
            (if tests then "jitterbug-wasm" else "jitterbug-web")
            + lib.optionalString (!simd) "-nosimd"
            + lib.optionalString threads "-threads";
          inherit version src;
          nativeBuildInputs = [
            pkgs.cmake
            pkgs.ninja
            pkgs.emscripten
            pkgs.nodejs
            pkgs.jq
          ];
          # The CMake hook would configure for the build machine.
          dontUseCmakeConfigure = true;
          configurePhase = ''
            runHook preConfigure
            export HOME=$TMPDIR
            export EM_CACHE=$TMPDIR/emscripten-cache
            cp -r ${emscriptenCache pkgs} $EM_CACHE
            chmod -R u+w $EM_CACHE
            emcmake cmake -S . -B build -G Ninja \
              -DCMAKE_BUILD_TYPE=Release \
              -DJB_WERROR=ON \
              -DJB_VULKAN=ON \
              -DJB_TESTS=${if tests then "ON" else "OFF"} \
              -DJB_EXAMPLES=ON \
              -DJB_TOOLS=${if tests then "ON" else "OFF"} \
              -DJB_WASM_SIMD=${if simd then "ON" else "OFF"} \
              -DJB_WASM_THREADS=${if threads then "ON" else "OFF"} \
              -DJB_DEMO_GEOM_TESTS=${if simd && !threads then "ON" else "OFF"} \
              -DJB_DETERMINISM_SHORT=${if threads then "OFF" else "ON"} \
              -DJB_CONFORMANCE_FETCHED=${fetchedLists pkgs}
            runHook postConfigure
          '';
          buildPhase = ''
            runHook preBuild
            cmake --build build -j $NIX_BUILD_CORES
            runHook postBuild
          '';
          doCheck = true;
          # The tests, or for the page alone its module test (the frames
          # through the functions index.html calls, against expected.txt;
          # the threaded module's on four threads too).
          checkPhase = ''
            runHook preCheck
          ''
          + (
            if tests then
              ''
                (cd build && ${noRebless})
                ctest --test-dir build --output-on-failure -j $NIX_BUILD_CORES
              ''
            else
              # Afterglow: every 23rd frame of each run (as the ctest), from
              # 0 and, threaded, from 11 on four threads a context; the
              # reader of expected.txt; and single-threaded the page as
              # CMake leaves it in web/ (afterglow_page), which is what
              # installs. The other pages: every run of expected.txt.
              ''
                cat > checks <<'EOF'
                node examples/afterglow/web/test-module.cjs build/examples/afterglow/afterglow${suffix}.js examples/afterglow examples/afterglow/expected.txt 23 0
                node examples/afterglow/web/test-reference.cjs examples/afterglow/expected.txt
                node examples/demo/web/test-module.cjs build/examples/demo/demo${suffix}.js examples/demo/web/index.html examples/demo/expected.txt
                node examples/first-light/web/test-module.cjs build/examples/first-light/first-light${suffix}.js examples/first-light/web/index.html examples/first-light/expected.txt
                ${
                  if threads then
                    ''
                      node examples/afterglow/web/test-module.cjs build/examples/afterglow/afterglow-threads.js examples/afterglow examples/afterglow/expected.txt 23 11 4
                      node examples/demo/web/test-module.cjs build/examples/demo/demo-threads.js examples/demo/web/index.html examples/demo/expected.txt 4
                      node examples/first-light/web/test-module.cjs build/examples/first-light/first-light-threads.js examples/first-light/web/index.html examples/first-light/expected.txt 4''
                  else
                    "node examples/afterglow/web/test-page.cjs build/examples/afterglow/web examples/afterglow"
                }
                EOF
                xargs -P $NIX_BUILD_CORES -I{} sh -c '{}' < checks
              ''
          )
          + ''
            runHook postCheck
          '';
          installPhase = ''
            runHook preInstall
            mkdir -p $out
          ''
          + (
            if tests then
              ''
                cp build/Testing/Temporary/LastTest.log $out/
                # jb-bench for Node: node $out/jb-bench.js (docs/performance.md)
                cp build/tools/jb-bench/jb-bench.{js,wasm} $out/
              ''
            else if threads then
              ''
                for page in first-light demo afterglow; do
                  mkdir $out/$page
                  cp build/examples/$page/$page-threads.{js,wasm} $out/$page/
                done
              ''
            else
              # Afterglow's served page as CMake leaves it in web/
              # (afterglow-page: its renderer worker and module beside it,
              # the service worker and the single file), without the cues it
              # was made from.
              ''
                mkdir $out/{first-light,demo,afterglow}
                cp build/examples/afterglow/web/{index.html,renderer.js,worker.js,afterglow.js,afterglow.wasm} $out/afterglow/
                cp build/examples/afterglow/web/{coi-serviceworker.js,coi-serviceworker.LICENSE} $out/afterglow/
                cp build/examples/afterglow/web/afterglow-offline.html $out/afterglow/
                for page in first-light demo; do
                  cp build/examples/$page/{index.html,coi-serviceworker.js,coi-serviceworker.LICENSE} $out/$page/
                  cp build/examples/$page/$page.{js,wasm} $out/$page/
                done
              ''
          )
          + ''
            runHook postInstall
          '';
          meta = {
            description = "jitterbug built with emscripten";
            license = lib.licenses.zlib;
            platforms = supportedSystems;
          };
        };
      # tools/jb-bench, optimised as a user's build is (CMake's Release,
      # with the stdenv's usual hardening flags), to run on any machine:
      #   nix build .#bench && result/bin/jb-bench
      # or nix copy it to another machine (docs/performance.md). The
      # check runs its --check, which times nothing.
      bench =
        pkgs:
        pkgs.clangStdenv.mkDerivation {
          pname = "jb-bench";
          inherit version src;
          nativeBuildInputs = [
            pkgs.cmake
            pkgs.ninja
          ];
          cmakeBuildType = "Release";
          cmakeFlags = [
            (lib.cmakeBool "JB_WERROR" true)
            (lib.cmakeBool "JB_TESTS" false)
            (lib.cmakeBool "JB_EXAMPLES" false)
            (lib.cmakeBool "JB_TOOLS" true)
            (lib.cmakeFeature "JB_VULKAN" "OFF")
          ];
          doInstallCheck = true;
          installCheckPhase = ''
            runHook preInstallCheck
            $out/bin/jb-bench --check
            runHook postInstallCheck
          '';
          meta = {
            description = "jitterbug's frame-time benchmark";
            license = lib.licenses.zlib;
            platforms = supportedSystems;
            mainProgram = "jb-bench";
          };
        };

      # The conformance lists recorded from the pinned sources
      # (docs/testing.md, "Conformance tests and the recorder"):
      # $out/tests/conformance/*.jbc for
      # all 13 programs, the console's dumps and logs as
      # third_party/ps1-tests/gpu has them, both licences and NOTICE.md. Three
      # programs' lists and dumps exist only here, never in the repository
      # (third_party/ps1-tests/README.md); every jitterbug build below gets
      # this output as JB_CONFORMANCE_FETCHED. The recorder records each
      # program twice and checks the two agree.
      conformanceLists =
        pkgs:
        pkgs.clangStdenv.mkDerivation {
          pname = "jitterbug-conformance-lists";
          inherit version;
          src = lib.fileset.toSource {
            root = ./.;
            fileset = lib.fileset.unions [
              ./tools/conformance-record
              ./tests/conformance/jbc_format.h
            ];
          };
          nativeBuildInputs = [
            pkgs.cmake
            pkgs.ninja
          ];
          dontUseCmakeConfigure = true;
          buildPhase = ''
            runHook preBuild
            . tools/conformance-record/pins.sh
            [ "$PS1_TESTS_REV" = ${ps1-tests.rev} ] && [ "$PSN00BSDK_REV" = ${psn00bsdk.rev} ] ||
              { echo "flake.nix and tools/conformance-record/pins.sh pin different commits"; exit 1; }
            # Every ps1-tests-* input is a commit programs.txt names, and the
            # other way round (record.sh fails on a commit it is not given).
            for a in ${lib.concatStringsSep " " programSources}; do
              awk '!/^#/' tools/conformance-record/programs.txt | grep -qw "''${a%%=*}" ||
                { echo "flake.nix: ''${a%%=*} is not in programs.txt"; exit 1; }
            done
            bash tools/conformance-record/record.sh ${ps1-tests} ${psn00bsdk} "$TMPDIR/work" "$out" \
              ${lib.concatStringsSep " " programSources}
            runHook postBuild
          '';
          dontInstall = true;
          meta = {
            description = "ps1-tests' GPU programs recorded as conformance lists, for local testing";
            platforms = supportedSystems;
          };
        };

      # The checked-in lists, dumps and logs are what the recorder makes, and
      # nothing of the programs fixtures.txt marks "fetched" is checked in.
      conformanceRecordCheck =
        pkgs:
        let
          lists = conformanceLists pkgs;
        in
        pkgs.runCommand "jitterbug-conformance-record" { } ''
          fixtures=${src}/tests/conformance/fixtures.txt
          awk '!/^#/ && NF >= 7 && $2 == "repo" { print $1 }' $fixtures | sort >repo
          awk '!/^#/ && NF >= 7 && $2 == "fetched" { print $1 }' $fixtures | sort >fetched
          awk '!/^#/ && NF >= 7 { print $1 }' $fixtures | sort >all
          (cd ${lists}/tests/conformance && ls *.jbc | sed 's/\.jbc$//') | sort >made
          diff all made
          (cd ${src}/tests/conformance && ls *.jbc | sed 's/\.jbc$//') | sort >checked-in
          diff repo checked-in
          (cd ${src}/third_party/ps1-tests/gpu && ls) | sort >checked-in-results
          diff repo checked-in-results
          n=0
          while read -r p; do
            cmp ${lists}/tests/conformance/$p.jbc ${src}/tests/conformance/$p.jbc
            (cd ${lists}/third_party/ps1-tests/gpu/$p && ls) >made-files
            (cd ${src}/third_party/ps1-tests/gpu/$p && ls) >checked-in-files
            diff made-files checked-in-files
            for f in $(cat made-files); do
              cmp ${lists}/third_party/ps1-tests/gpu/$p/$f ${src}/third_party/ps1-tests/gpu/$p/$f
            done
            n=$((n + 1))
          done <repo
          cmp ${lists}/third_party/ps1-tests/LICENSE ${src}/third_party/ps1-tests/LICENSE
          # Every line's identity (NAME WORDS CHECKSUM REFERENCE REFSUM) is the
          # recording's, fetched programs included
          # (tests/conformance/FORMAT.md, "Fixture tables").
          awk '!/^#/ && NF >= 8 { print $1, $6, $7, $3, $8 }' $fixtures | sort >table-identity
          sort ${lists}/fixtures-identity.txt >made-identity
          diff table-identity made-identity
          while read -r p; do
            if [ -e ${src}/tests/conformance/$p.jbc ] || [ -e ${src}/third_party/ps1-tests/gpu/$p ]; then
              echo "$p is fetched-only (fixtures.txt), but its list or dump is checked in"
              exit 1
            fi
          done <fetched
          if [ -e ${src}/third_party/psn00bsdk ]; then
            echo "third_party/psn00bsdk: nothing of the SDK is checked in"
            exit 1
          fi
          echo "$n checked-in lists, dumps and logs identical to the recording;" \
            "$(wc -l <fetched) fetched-only programs, none of them checked in"
          touch $out
        '';

      # Differential fuzzing against psxstack's GPU (docs/testing.md,
      # "Differential fuzzing"), on fixed seeds. What passes or fails it: the
      # generated streams'
      # hashes (hashes.txt), strict mode (600 streams of seed 1: any
      # difference fails), bounded mode (200 streams of seed 1: any pixel
      # outside the bounded residual fails), the mask check's invariant on
      # synthetic images (invariants), whole-stream transcripts that must
      # play back with no difference, the tool's fixed cases (cases.sh),
      # the mutation self-test (selftest.sh:
      # ten deliberate bugs, each caught by exactly the modes recorded,
      # line-clip by tests/line_clip.c, three fixed streams, and every
      # failure reproduced, saved and played back failing), and the tool
      # built with ASan and UBSan on shorter runs (any report fails). For the log only: psxstack against the console's dumps, the assumptions probe, a
      # short exploratory run (its labels are hypotheses, never a pass; its
      # focuses, xflip among them, are for looking at one rule and are not
      # run here) and the open-question lists through both renderers.
      fuzzDiffCheck =
        pkgs:
        pkgs.clangStdenv.mkDerivation {
          pname = "jitterbug-fuzz-diff";
          inherit version src;
          nativeBuildInputs = [
            pkgs.cmake
            pkgs.ninja
          ];
          dontUseCmakeConfigure = true;
          # The sanitized build (as the library's sanitize check).
          hardeningDisable = [ "all" ];
          buildPhase = ''
            runHook preBuild
            . tools/fuzz-diff/pin.sh
            [ "$PSXSTACK_REV" = ${psxstack.rev} ] ||
              { echo "flake.nix and tools/fuzz-diff/pin.sh pin different commits"; exit 1; }
            cmake -S tools/fuzz-diff -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DJB_WERROR=ON \
              -DPSXSTACK_DIR=${psxstack}
            cmake --build build -j $NIX_BUILD_CORES
            # All 13 lists: the checked-in ones (with lines' exclusion) and
            # the fetched-only ones from the recorder's output.
            mkdir lists
            cp tests/conformance/*.jbc tests/conformance/*.exclude lists/
            cp -n ${conformanceLists pkgs}/tests/conformance/*.jbc lists/
            [ "$(ls lists/*.jbc | wc -l)" = 13 ]
            build/fuzz-diff conformance lists ${conformanceLists pkgs}/third_party/ps1-tests/gpu
            build/fuzz-diff assumptions
            # The checks.
            build/fuzz-diff hash --streams 300 | diff - tools/fuzz-diff/hashes.txt
            build/fuzz-diff strict --seed 1 --streams 600 --repros 3 --max-failures 3
            build/fuzz-diff bounded --seed 1 --streams 200 --repros 3 --max-failures 3
            build/fuzz-diff invariants
            # A saved transcript of a stream that passes must play back the
            # same on both sides (no false alarm from the saving or play).
            mkdir -p whole/b
            build/fuzz-diff repro 1 0 --mode strict --whole --out whole
            build/fuzz-diff repro 1 0 --mode bounded --whole --out whole/b
            build/fuzz-diff play whole/*.jbc whole/b/*.jbc
            # The tool's fixed cases (cases.sh): lists play must judge
            # right (a GP1(00h) mid-list, GP0 ops of several commands or
            # part of one) and inputs it must refuse.
            sh tools/fuzz-diff/cases.sh build/fuzz-diff "$TMPDIR/cases"
            sh tools/fuzz-diff/selftest.sh ${psxstack} "$TMPDIR/selftest" 600 200
            # The same tool under ASan and UBSan, shorter: every generator,
            # strict, bounded, and exploratory streams with shrinking.
            cmake -S tools/fuzz-diff -B build-san -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
              -DJB_WERROR=ON -DJB_SANITIZE=ON -DPSXSTACK_DIR=${psxstack}
            cmake --build build-san -j $NIX_BUILD_CORES
            export UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1
            build-san/fuzz-diff hash --streams 300 | diff - tools/fuzz-diff/hashes.txt
            build-san/fuzz-diff strict --seed 1 --streams 100 --repros 0
            build-san/fuzz-diff bounded --seed 1 --streams 40 --repros 0
            build-san/fuzz-diff invariants
            sh tools/fuzz-diff/cases.sh build-san/fuzz-diff "$TMPDIR/cases-san"
            build-san/fuzz-diff run --seed 1 --streams 20 --repros 1 --quiet > /dev/null
            # For the log.
            build/fuzz-diff run --seed 1 --streams 60 --repros 0 --quiet
            build/fuzz-diff play tests/conformance/open/*.jbc || true
            runHook postBuild
          '';
          installPhase = ''
            touch $out
          '';
          meta = {
            description = "jitterbug against psxstack's GPU on fixed seeds";
            platforms = supportedSystems;
          };
        };
      # third_party/ps1-tests/gte is what tools/gte-cases converts from the
      # pinned ps1-tests.
      gteCasesCheck =
        pkgs:
        pkgs.runCommand "jitterbug-gte-cases"
          {
            nativeBuildInputs = [ pkgs.python3 ];
          }
          ''
            PS1_TESTS_DIR=${ps1-tests} bash ${src}/tools/gte-cases/regen.sh --check
            touch $out
          '';

      # The source release: every tracked file (what `git archive
      # --prefix=jitterbug-VERSION/ HEAD` gives from a clean commit), as
      # $out/jitterbug-VERSION.tar.gz, the same bytes from the same tree.
      # It builds and tests offline with CMake alone: the flake's other
      # inputs are only for the conformance recorder, fuzz-diff and the GTE
      # cases (checks.package).
      sourceTarball =
        pkgs:
        pkgs.runCommand "jitterbug-${version}-source" { } ''
          mkdir -p $out
          tar --sort=name --mtime=@1 --owner=0 --group=0 --numeric-owner \
            --mode=u+w,go-w,a+rX --transform 's,^\.,jitterbug-${version},' \
            -C ${self} -cf - . | gzip -9n > $out/jitterbug-${version}.tar.gz
        '';

      # What a user of the release gets (tests/package/check.cmake): the
      # source tarball configured with nothing but CMake (and what the
      # Vulkan backend needs to build: its headers and glslang), built, and
      # its tests run (no JB_CONFORMANCE_FETCHED: the fetched-only programs
      # are left out, as the status says; no lavapipe: the Vulkan tests
      # that need a device are left out); then installed, static and shared
      # (also with absolute library and header directories in the prefix),
      # with the Vulkan backend and without, and for wasm32 (with the Vulkan
      # backend's stub), into a prefix that is then moved, and the consumers
      # built against each through find_package, pkg-config (not wasm) and
      # add_subdirectory, and run, the Vulkan one with no loader (the stub
      # on wasm32) and on lavapipe.
      # Without lavapipe (hasLavapipe: macOS), the Vulkan consumers run with
      # no loader alone.
      packageCheck =
        pkgs:
        pkgs.clangStdenv.mkDerivation {
          pname = "jitterbug-package";
          inherit version;
          src = "${sourceTarball pkgs}/jitterbug-${version}.tar.gz";
          nativeBuildInputs = [
            pkgs.cmake
            pkgs.ninja
            pkgs.pkg-config
            pkgs.emscripten
            pkgs.nodejs
            pkgs.glslang
          ];
          buildInputs = [ pkgs.vulkan-headers ];
          dontUseCmakeConfigure = true;
          buildPhase = ''
            runHook preBuild
            export HOME=$TMPDIR
            # The short runs: the clang check has the repeats.
            cmake -S . -B build -G Ninja -DJB_DETERMINISM_SHORT=ON -DJB_DEMO_GEOM_TESTS=OFF
            cmake --build build -j $NIX_BUILD_CORES
            # emscripten's writable cache, as in the wasm builds.
            export EM_CACHE=$TMPDIR/emscripten-cache
            cp -r ${emscriptenCache pkgs} $EM_CACHE
            chmod -R u+w $EM_CACHE
            # The consumers on lavapipe, through the loader they open.
            vulkan="-DVULKAN=ON${lib.optionalString (hasLavapipe pkgs) " -DLAVAPIPE_ICD=${lavapipeIcd pkgs} -DVULKAN_LOADER_DIR=${pkgs.vulkan-loader}/lib"}"
            # The installs, side by side, each building in a directory of
            # its own: name and options.
            {
              for shared in OFF ON; do
                echo "$shared -DSHARED=$shared $vulkan"
                # Without the Vulkan backend: none of it installed.
                echo "novk-$shared -DSHARED=$shared"
                # With absolute install directories in the prefix, installed
                # with --prefix elsewhere.
                echo "absolute-$shared -DSHARED=$shared $vulkan -DABSOLUTE=ON"
              done
              # The same with the library directory as the prefix itself
              # (shared: the tools' RPATH), and written with a trailing /.
              echo "absolute-root -DSHARED=ON $vulkan -DABSOLUTE=ROOT"
              echo "absolute-slash -DSHARED=OFF $vulkan -DABSOLUTE=SLASH"
              echo "wasm -DVULKAN=ON -DTOOLCHAIN=${pkgs.emscripten}/share/emscripten/cmake/Modules/Platform/Emscripten.cmake -DEMULATOR=${pkgs.nodejs}/bin/node"
            } > installs
            install() {
              local name=$1
              shift
              [ $name = wasm ] || set -- "$@" -DCC=$CC
              cmake -DSOURCE=$PWD -DWORK=$TMPDIR/package-$name -DGENERATOR=Ninja "$@" \
                -P tests/package/check.cmake > $TMPDIR/$name.log 2>&1 ||
                { cat $TMPDIR/$name.log; echo "package $name: failed"; return 1; }
              echo "package $name: passed"
            }
            export -f install
            CMAKE_BUILD_PARALLEL_LEVEL=2 xargs -P $(((NIX_BUILD_CORES + 1) / 2)) -L 1 \
              bash -c 'install "$@"' install < installs
            [ $(ls -d $TMPDIR/package-* | wc -l) = 9 ]
            ctest --test-dir build --output-on-failure -j $NIX_BUILD_CORES
            runHook postBuild
          '';
          installPhase = ''
            mkdir -p $out
            cp build/Testing/Temporary/LastTest.log $out/
          '';
          meta = {
            description = "jitterbug's release tarball, built, tested, installed and used";
            platforms = supportedSystems;
          };
        };

      # A Nix user's build against the flake's packages: packages.default
      # (static, with the tools and the Vulkan backend) and the shared
      # library's build, through find_package and pkg-config, the Vulkan
      # consumer with no loader and on lavapipe.
      # Without lavapipe (hasLavapipe: macOS), the Vulkan consumer runs with
      # no loader alone.
      packageNixCheck =
        pkgs:
        pkgs.clangStdenv.mkDerivation {
          pname = "jitterbug-package-nix";
          inherit version;
          src = lib.fileset.toSource {
            root = ./.;
            fileset = ./tests/package;
          };
          nativeBuildInputs = [
            pkgs.cmake
            pkgs.ninja
            pkgs.pkg-config
          ];
          # Not buildInputs: the compiler wrapper would then add their
          # include and library paths itself and hide a wrong .pc or CMake
          # package. check.cmake finds each through PREFIX alone.
          dontUseCmakeConfigure = true;
          buildPhase = ''
            runHook preBuild
            export HOME=$TMPDIR
            # The packages open their own vulkan-loader (JB_VULKAN_LOADER_DEFAULT): the
            # consumers run on lavapipe with no library path.
            vulkan="-DVULKAN=ON${lib.optionalString (hasLavapipe pkgs) " -DLAVAPIPE_ICD=${lavapipeIcd pkgs} -DLOADER_DEFAULT=ON"}"
            cmake -DPREFIX=${jitterbug pkgs { }} -DTOOLS=ON $vulkan -DWORK=$TMPDIR/static \
              -DGENERATOR=Ninja -DCC=$CC -P tests/package/check.cmake
            cmake -DPREFIX=${
              jitterbug pkgs {
                shared = true;
                vkSuite = "SHARED";
                full = false;
              }
            } -DSHARED=ON -DTOOLS=ON $vulkan \
              -DWORK=$TMPDIR/shared -DGENERATOR=Ninja -DCC=$CC -P tests/package/check.cmake
            runHook postBuild
          '';
          installPhase = ''
            touch $out
          '';
          meta = {
            description = "A consumer of jitterbug's Nix packages";
            platforms = supportedSystems;
          };
        };

      # The ABI checks (docs/testing.md, "ABI checks"): the libraries as a
      # release's shared build has them, with debug information. The
      # baseline's (inputs.abi-baseline) and this tree's are made alike, by
      # the same compiler; plant is a break of tests/abi/plant.sh to put
      # into the source first, vulkan whether to build jitterbug_vk too.
      abiLibs =
        pkgs:
        {
          name,
          source ? lib.fileset.toSource {
            root = ./.;
            fileset = lib.fileset.unions [
              ./CMakeLists.txt
              ./LICENSE
              ./cmake
              ./include
              ./src
            ];
          },
          plant ? null,
          vulkan ? true,
        }:
        pkgs.clangStdenv.mkDerivation {
          name = "jitterbug-abi-${name}";
          src = source;
          postPatch = lib.optionalString (plant != null) ''
            bash ${./tests/abi/plant.sh} ${plant}
          '';
          nativeBuildInputs = [
            pkgs.cmake
            pkgs.ninja
          ]
          ++ lib.optionals vulkan [ pkgs.glslang ];
          buildInputs = lib.optionals vulkan [ pkgs.vulkan-headers ];
          cmakeBuildType = "RelWithDebInfo";
          cmakeFlags = [
            (lib.cmakeBool "BUILD_SHARED_LIBS" true)
            (lib.cmakeBool "JB_TESTS" false)
            (lib.cmakeFeature "JB_VULKAN" (if vulkan then "ON" else "OFF"))
          ];
          dontStrip = true;
        };
      abiBaseline =
        pkgs:
        abiLibs pkgs {
          name = "baseline";
          source = abi-baseline;
        };
      abiBaseline2 =
        pkgs:
        abiLibs pkgs {
          name = "baseline-2";
          source = abi-baseline-2;
        };
      abiCurrent = pkgs: abiLibs pkgs { name = "current"; };
      # This tree's with a break in the core (tests/abi/plant.sh); its
      # jitterbug_vk is then abiCurrent's.
      abiPlanted =
        pkgs: plant:
        abiLibs pkgs {
          name = plant;
          inherit plant;
          vulkan = lib.hasPrefix "vk-" plant;
        };

      # checks.abi: abidiff on both libraries (tests/abi/abidiff.sh), which
      # must pass this tree's and an added function, and fail each break
      # with abidiff's own status; and tests/abi/tables.h must be what
      # tables.py writes from the headers.
      abiCheck =
        pkgs:
        let
          planted = abiPlanted pkgs;
        in
        pkgs.runCommand "jitterbug-abi"
          {
            nativeBuildInputs = [
              pkgs.libabigail
              pkgs.binutils
              pkgs.python3
            ];
          }
          ''
            # The pinned tables are the headers', nothing left out.
            tables() { # tables INCLUDE
              rm -rf tables
              mkdir -p tables/tests/abi
              cp ${./tests/abi/tables.py} tables/tests/abi/tables.py
              cp ${./tests/abi/tables.h} tables/tests/abi/tables.h
              cp ${./tests/abi_layout.c} tables/tests/abi_layout.c
              cp -r $1 tables/include
              chmod -R u+w tables
              python3 tables/tests/abi/tables.py ${pkgs.clang.cc}/bin/clang --check
            }
            tables ${./include}
            abidiff="bash ${./tests/abi/abidiff.sh}"
            must_fail="bash ${./tests/abi/must_fail.sh}"
            base=${abiBaseline pkgs}
            echo "the baseline: ${abi-baseline.rev or "a local override"}"
            $abidiff jitterbug $base ${abiCurrent pkgs}
            $abidiff jitterbug_vk $base ${abiCurrent pkgs}
            echo "the second baseline: ${abi-baseline-2.rev or "a local override"}"
            $abidiff jitterbug ${abiBaseline2 pkgs} ${abiCurrent pkgs}
            $abidiff jitterbug_vk ${abiBaseline2 pkgs} ${abiCurrent pkgs}
            $abidiff jitterbug $base ${planted "added-function"}
            export -f tables
            unpinned() { # unpinned DECLARATION TEXT
              rm -rf planted
              cp -r ${./include} planted
              chmod -R u+w planted
              sed -i "s/^enum { JB_LAYER_OVERLAY/$1\n&/" planted/jitterbug.h
              $must_fail 1 "$2" bash -c 'tables planted'
            }
            unpinned 'enum { JB_PLANTED = 1 };' 'tables.h is not what'
            unpinned 'typedef struct { int value; } jb_planted;' 'jb_planted: not a kind of type'
            unpinned 'typedef void (*jb_planted)(int);' 'jb_planted: not a kind of type'
            unpinned '#define JB_PLANTED(x) (x)' 'JB_PLANTED: a macro with parameters'
            $must_fail 4 "'int planted'" $abidiff jitterbug $base ${planted "tail-field"}
            $must_fail 12 '1 Removed function' $abidiff jitterbug $base ${planted "removed-symbol"}
            $must_fail 4 "'int planted'" $abidiff jitterbug_vk $base ${planted "vk-field"}
            for name in jitterbug jitterbug_vk; do
              mkdir -p stripped/lib
              cp -r ${abiCurrent pkgs}/include stripped/
              strip --strip-debug -o stripped/lib/lib$name.so ${abiCurrent pkgs}/lib/lib$name.so
              $must_fail 100 'no debug information in .*/stripped/' $abidiff $name $base stripped
              chmod -R u+w stripped
            done
            $must_fail 100 'compared with itself' $abidiff jitterbug $base $base
            touch $out
          '';

      # checks.old-binary: tests/abi/consumer.c built against the baseline's
      # headers and libraries, as C99 and as C++11, then run with this
      # tree's libraries (tests/abi/old_binary.sh), on the software backend
      # and on lavapipe; the same sources built against this tree's headers;
      # and the breaks an old program must notice.
      oldBinaryCheck =
        pkgs:
        let
          planted = abiPlanted pkgs;
        in
        pkgs.clangStdenv.mkDerivation {
          name = "jitterbug-old-binary";
          src = lib.fileset.toSource {
            root = ./tests/abi;
            fileset = ./tests/abi;
          };
          # The programs name no library directory: what they load is what
          # old_binary.sh gives them.
          NIX_DONT_SET_RPATH = true;
          LAVAPIPE_ICD = lavapipeIcd pkgs;
          VULKAN_LOADER = vulkanLoader pkgs;
          FILES = "${abi-baseline}/tests/files/expected";
          buildPhase = ''
            runHook preBuild
            for libs in old=${abiBaseline pkgs} old2=${abiBaseline2 pkgs} new=${abiCurrent pkgs}; do
              flags="-pedantic-errors -Wall -Wextra -O2 -I''${libs#*=}/include"
              link="-L''${libs#*=}/lib -ljitterbug_vk -ljitterbug"
              $CC -std=c99 $flags consumer.c -o ''${libs%%=*}-c99 $link
              $CXX -std=c++11 $flags consumer.cpp -o ''${libs%%=*}-cxx11 $link \
                -static-libstdc++ -static-libgcc
            done
            runHook postBuild
          '';
          doCheck = true;
          checkPhase = ''
            runHook preCheck
            run="bash old_binary.sh"
            must_fail="bash must_fail.sh"
            base=${abiBaseline pkgs} new=${abiCurrent pkgs}
            echo "the baseline: ${abi-baseline.rev or "a local override"}"
            # Side by side (most of a run is lavapipe compiling shaders), at
            # most NIX_BUILD_CORES at once.
            jobs=()
            job() {
              while [ "$(jobs -rp | wc -l)" -ge "$NIX_BUILD_CORES" ]; do sleep 0.1; done
              "$@" > job-''${#jobs[@]}.log 2>&1 &
              jobs+=($!)
            }
            # The known hashes are the baseline's own.
            job $run --own ./old-c99 $base $base $base software vulkan
            # The check itself: old programs, this tree's libraries.
            job $run ./old-c99 $base $new $new software vulkan fallback
            job $run ./old-cxx11 $base $new $new software vulkan fallback
            # The same with the second baseline's.
            echo "the second baseline: ${abi-baseline-2.rev or "a local override"}"
            base2=${abiBaseline2 pkgs} files2=${abi-baseline-2}/tests/files/expected
            job env FILES=$files2 $run --own ./old2-c99 $base2 $base2 $base2 software vulkan
            job env FILES=$files2 $run ./old2-c99 $base2 $new $new software vulkan fallback
            job env FILES=$files2 $run ./old2-cxx11 $base2 $new $new software vulkan fallback
            # A core of another release: refused by this tree's jitterbug_vk,
            # with Vulkan there to be had.
            job $run ./old-c99 $base ${planted "core-version"} $new skew
            # Their sources with this tree's headers.
            job $run --own ./new-c99 $new $new $new software vulkan fallback
            job $run --own ./new-cxx11 $new $new $new software vulkan fallback
            # The breaks.
            job $must_fail 1 'jb_draw_mesh_ex: planted 0xa5a5a5a5 is not 0' \
              $run ./old-c99 $base ${planted "tail-field-read"} $new software
            job $must_fail 1 'hash "1x console blend 1": 0x[0-9a-f]+ is not the known one' \
              $run ./old-c99 $base ${planted "blend-mapping"} $new software
            job $must_fail 1 'written past the last device' \
              $run ./old-c99 $base $new ${planted "vk-field"} vulkan
            job $must_fail 1 'a context on a backend of another release: got 1, want 0' \
              $run ./old-c99 $base ${planted "core-version"} ${planted "vk-handshake"} skew
            # The wrong libraries: refused before the run, and by the program.
            job $must_fail 100 'is what ./old-c99 was built against' \
              $run ./old-c99 $base $base $base software
            job $must_fail 3 'the wrong libraries are loaded' \
              env LD_LIBRARY_PATH=$base/lib ./old-c99 software --files $FILES \
              --core $(realpath $new/lib/libjitterbug.so) --vk $(realpath $new/lib/libjitterbug_vk.so)
            failed=0
            for i in "''${!jobs[@]}"; do
              wait "''${jobs[$i]}" || failed=$((failed + 1))
              cat job-$i.log
            done
            echo "''${#jobs[@]} jobs, $failed failed"
            [ $failed = 0 ]
            runHook postCheck
          '';
          installPhase = "touch $out";
        };

      # examples/raylib-settings, the program alone (bin/raylib-settings):
      # first-light in a raylib window with a settings menu. Its
      # --self-test (the settings layer, without a window) runs as it
      # builds, on lavapipe with Khronos' validation layer, and must
      # compare frames drawn on Vulkan (--require-vulkan); then its
      # --gl-test (raylib's shapes composited with the frame by OpenGL, in
      # a hidden window), on Mesa's llvmpipe under Xvfb. The only build
      # with raylib and raygui (checks.raylib-settings); the library's
      # builds leave the example out. Running the window needs the
      # system's OpenGL driver (on NixOS, /run/opengl-driver).
      # On macOS, with no lavapipe and no GPU to count on, its --self-test
      # runs on the software backend (no Vulkan loader) and its --gl-test
      # is skipped (77) with no window server; on the GPU it is
      # packages.raylib-settings-gpu (darwinVk).
      raylibSettings =
        pkgs:
        pkgs.clangStdenv.mkDerivation {
          pname = "raylib-settings";
          inherit version src;
          nativeBuildInputs = [
            pkgs.cmake
            pkgs.ninja
            pkgs.glslang
          ];
          buildInputs = [
            pkgs.vulkan-headers
            pkgs.vulkan-loader
            pkgs.raylib
            pkgs.raygui
          ];
          cmakeFlags = [
            (lib.cmakeBool "JB_WERROR" true)
            (lib.cmakeBool "JB_TESTS" false)
            (lib.cmakeBool "JB_INSTALL" false)
            (lib.cmakeBool "JB_EXAMPLES" true)
            (lib.cmakeFeature "JB_VULKAN" "ON")
            (lib.cmakeFeature "JB_VULKAN_LOADER_DEFAULT" (vulkanLoader pkgs))
          ];
          ninjaFlags = [ "raylib-settings" ];
          doCheck = true;
          nativeCheckInputs = lib.optionals (hasLavapipe pkgs) [
            pkgs.vulkan-validation-layers
            pkgs.xvfb-run
          ];
          checkPhase =
            if !hasLavapipe pkgs then
              ''
                runHook preCheck
                export HOME=$TMPDIR
                JB_VULKAN_LOADER=$TMPDIR/no-vulkan/libvulkan.1.dylib \
                  examples/raylib-settings/raylib-settings --self-test
                rc=0
                examples/raylib-settings/raylib-settings --gl-test || rc=$?
                [ "$rc" = 0 ] || [ "$rc" = 77 ]
                runHook postCheck
              ''
            else
              ''
                runHook preCheck
                HOME=$TMPDIR VK_DRIVER_FILES=${lavapipeIcd pkgs} VK_LOADER_LAYERS_DISABLE='~implicit~' \
                  VK_ADD_LAYER_PATH=${validationLayers pkgs} JB_VULKAN_VALIDATION=1 \
                  examples/raylib-settings/raylib-settings --self-test --require-vulkan 2>&1 \
                  | tee self-test.log
                [ "''${PIPESTATUS[0]}" = 0 ]
                if grep -q "Vulkan validation error" self-test.log; then exit 1; fi
                # The composite's pixels on OpenGL: Mesa's GLX (llvmpipe) for
                # libglvnd, on Xvfb; it must run here, not skip (77).
                HOME=$TMPDIR XDG_RUNTIME_DIR=$TMPDIR LD_LIBRARY_PATH=${pkgs.mesa}/lib \
                  __GLX_VENDOR_LIBRARY_NAME=mesa \
                  LIBGL_DRIVERS_PATH=${pkgs.mesa}/lib/dri \
                  xvfb-run -a -s "-screen 0 640x480x24" \
                  examples/raylib-settings/raylib-settings --gl-test 2>&1 | tee gl-test.log
                [ "''${PIPESTATUS[0]}" = 0 ]
                runHook postCheck
              '';
          installPhase = ''
            runHook preInstall
            install -Dm755 examples/raylib-settings/raylib-settings $out/bin/raylib-settings
            runHook postInstall
          '';
          meta = {
            description = "jitterbug in a raylib window, with a settings menu";
            license = lib.licenses.zlib;
            platforms = supportedSystems;
            mainProgram = "raylib-settings";
          };
        };

      # tools/jb-view with show's window (raylib 6 and raygui 5), the program
      # alone (bin/jb-view): the headless verbs, as in every build, and
      # `jb-view show`. jb-view's tests run as it builds (the show
      # self-test among them, and on Vulkan on lavapipe with Khronos'
      # validation layer), under Xvfb with Mesa's GLX (llvmpipe), where show
      # --window-test must run, not skip (77). The only build of jb-view
      # with the window (checks.jb-view): the library's builds have no
      # raylib, so their jb-view says it has none. Running the window needs
      # the system's OpenGL driver (on NixOS, /run/opengl-driver).
      # On macOS (no lavapipe) its Vulkan test runs in vk-moltenvk, on the
      # GPU (darwinVk), and there is no Xvfb: the build's user has no
      # window server, so the window test is skipped there (77), as
      # anywhere without a display.
      jbView =
        pkgs:
        let
          vulkan = hasLavapipe pkgs;
        in
        pkgs.clangStdenv.mkDerivation {
          pname = "jb-view";
          inherit version src;
          nativeBuildInputs = [
            pkgs.cmake
            pkgs.ninja
            pkgs.glslang
            # The JSON tests (jb_view_json*, and show's saved views').
            pkgs.python3
          ];
          buildInputs = [
            pkgs.vulkan-headers
            pkgs.vulkan-loader
            pkgs.raylib
            pkgs.raygui
          ];
          cmakeFlags = [
            (lib.cmakeBool "JB_WERROR" true)
            (lib.cmakeBool "JB_TESTS" true)
            (lib.cmakeBool "JB_TOOLS" true)
            (lib.cmakeBool "JB_INSTALL" false)
            (lib.cmakeFeature "JB_VIEW_WINDOW" "ON")
          ]
          ++ (
            if vulkan then
              [
                (lib.cmakeFeature "JB_VULKAN" "ON")
                (lib.cmakeFeature "JB_LAVAPIPE_ICD" (lavapipeIcd pkgs))
                (lib.cmakeFeature "JB_VK_LAYER_PATH" (validationLayers pkgs))
                (lib.cmakeFeature "JB_VULKAN_LOADER_DEFAULT" (vulkanLoader pkgs))
              ]
            else
              [
                (lib.cmakeFeature "JB_VULKAN" "ON")
                (lib.cmakeFeature "JB_VULKAN_LOADER_DEFAULT" (vulkanLoader pkgs))
              ]
          );
          # jb-view and what its tests use (tools/jb-view/CMakeLists.txt).
          ninjaFlags = [
            "jb-view"
            "jb-tex"
            "jb-mesh"
            "jb-view-probe"
            "test_jb_view_image"
          ];
          doCheck = true;
          nativeCheckInputs = lib.optionals vulkan [
            pkgs.vulkan-validation-layers
            pkgs.xvfb-run
          ];
          checkPhase =
            if vulkan then
              ''
                runHook preCheck
                export HOME=$TMPDIR XDG_RUNTIME_DIR=$TMPDIR
                LD_LIBRARY_PATH=${pkgs.mesa}/lib __GLX_VENDOR_LIBRARY_NAME=mesa \
                  LIBGL_DRIVERS_PATH=${pkgs.mesa}/lib/dri \
                  xvfb-run -a -s "-screen 0 1600x1000x24" \
                  ctest -R '^jb_view_' --output-on-failure -j $NIX_BUILD_CORES 2>&1 | tee ctest.log
                [ "''${PIPESTATUS[0]}" = 0 ]
                # The window opened and showed the frames.
                grep -Eq "jb_view_show_window +\.+ +Passed" ctest.log
                grep -Eq "jb_view_show_vk +\.+ +Passed" ctest.log
                runHook postCheck
              ''
            else
              ''
                runHook preCheck
                export HOME=$TMPDIR
                ctest -R '^jb_view_' --output-on-failure -j $NIX_BUILD_CORES
                runHook postCheck
              '';
          installPhase = ''
            runHook preInstall
            install -Dm755 tools/jb-view/jb-view $out/bin/jb-view
            runHook postInstall
          '';
          meta = {
            description = "jb-view, jitterbug's viewer, with its window (jb-view show)";
            license = lib.licenses.zlib;
            platforms = supportedSystems;
            mainProgram = "jb-view";
          };
        };

      # macOS: the Vulkan backend on MoltenVK, Vulkan on the Mac's own GPU
      # through Metal (Apple silicon: aarch64-darwin).
      darwinVk = rec {
        # nixpkgs' MoltenVK 1.4.2 is built against nixpkgs' SPIRV-Cross,
        # newer than the revision MoltenVK pins (its
        # ExternalRevisions/SPIRV-Cross_repo_revision), whose
        # CompilerMSL::Options MoltenVK's cache serialisation no longer
        # covers: every vkCreateInstance then prints "[MVK-BUILD-ERROR]
        # Cereal serialization Archive ..." to stdout, into what the tools'
        # tests compare (jb-view's JSON). This one is built against that
        # revision. A new MoltenVK pins another: the assertion asks for it.
        moltenvk =
          pkgs:
          assert lib.assertMsg (pkgs.moltenvk.version == "1.4.2")
            "flake.nix: MoltenVK ${pkgs.moltenvk.version}: update darwinVk's SPIRV-Cross revision to its ExternalRevisions/SPIRV-Cross_repo_revision";
          pkgs.moltenvk.override {
            spirv-cross = pkgs.spirv-cross.overrideAttrs {
              version = "1.4.2-moltenvk";
              src = pkgs.fetchFromGitHub {
                owner = "KhronosGroup";
                repo = "SPIRV-Cross";
                rev = "6c09849fe88c48eaed08413aa022aaa136a3a057";
                hash = "sha256-HjAVP+yMeybM8VQQO3aKmuxpvjA03EGjKUPWVQKoRuc=";
              };
            };
          };
        # Its driver manifest, which the tests load alone (JB_VK_TEST_ICD).
        icd = pkgs: "${moltenvk pkgs}/share/vulkan/icd.d/MoltenVK_icd.json";
        # Every Vulkan test on the Mac's GPU (JB_VK_TEST_DEVICE=Apple: any
        # Apple GPU's name begins with it) through MoltenVK, with Khronos'
        # validation layer: ctest -L vk, the device programs (vk_smoke,
        # vk_backend, vk_wide, vk_entry) and api_backend_* (the fake
        # loader's devices, and MoltenVK opened as the loader). It needs the
        # GPU, which a build reaches where Nix's sandbox is off, macOS's
        # default (`nix config show sandbox`: false).
        check =
          pkgs:
          pkgs.clangStdenv.mkDerivation {
            pname = "jitterbug-vk-moltenvk";
            inherit version src;
            nativeBuildInputs = [
              pkgs.cmake
              pkgs.ninja
              pkgs.glslang
              # jb-view's JSON tests.
              pkgs.python3
            ];
            buildInputs = [
              pkgs.vulkan-headers
              pkgs.vulkan-loader
            ];
            cmakeFlags = [
              (lib.cmakeBool "JB_WERROR" true)
              (lib.cmakeBool "JB_TESTS" true)
              (lib.cmakeBool "JB_TOOLS" true)
              (lib.cmakeBool "JB_EXAMPLES" true)
              (lib.cmakeFeature "JB_VULKAN" "ON")
              (lib.cmakeFeature "JB_VK_TEST_DEVICE" "Apple")
              (lib.cmakeFeature "JB_VK_TEST_ICD" (icd pkgs))
              (lib.cmakeFeature "JB_VK_TEST_VALIDATION" "ON")
              (lib.cmakeFeature "JB_VK_LAYER_PATH" (validationLayers pkgs))
              (lib.cmakeFeature "JB_VULKAN_LOADER_DEFAULT" (vulkanLoader pkgs))
            ];
            doCheck = true;
            nativeCheckInputs = [ pkgs.vulkan-validation-layers ];
            checkPhase = ''
              runHook preCheck
              # Metal's shader cache.
              export HOME=$TMPDIR
              ctest -L vk --output-on-failure -j $NIX_BUILD_CORES 2>&1 | tee vk.log
              [ "''${PIPESTATUS[0]}" = 0 ]
              ctest -R '^(vk_smoke|vk_backend_[0-9]+|vk_wide|vk_entry|api_backend_.*)$' \
                --output-on-failure -j $NIX_BUILD_CORES 2>&1 | tee device.log
              [ "''${PIPESTATUS[0]}" = 0 ]
              # On the GPU, and with MoltenVK as the loader too.
              grep -Eq "api_backend_moltenvk +\.+ +Passed" device.log
              grep -Eq "vk_backend_1 +\.+ +Passed" device.log
              runHook postCheck
            '';
            installPhase = ''
              runHook preInstall
              mkdir -p $out
              cp vk.log device.log $out/
              runHook postInstall
            '';
            meta = {
              description = "jitterbug's Vulkan tests on the Mac's GPU through MoltenVK";
              license = lib.licenses.zlib;
              platforms = [ "aarch64-darwin" ];
            };
          };
        # examples/raylib-settings (raylibSettings) on macOS: its --self-test
        # on the Mac's GPU through MoltenVK, with Khronos' validation layer,
        # comparing frames drawn on Vulkan (--require-vulkan); its
        # --gl-test needs a window, which the build's user cannot open (no
        # window server): skipped there (77), run where one opens.
        raylibSettingsGpu =
          pkgs:
          (raylibSettings pkgs).overrideAttrs {
            nativeCheckInputs = [ pkgs.vulkan-validation-layers ];
            checkPhase = ''
              runHook preCheck
              export HOME=$TMPDIR
              VK_DRIVER_FILES=${icd pkgs} VK_LOADER_LAYERS_DISABLE='~implicit~' \
                VK_ADD_LAYER_PATH=${validationLayers pkgs} JB_VULKAN_VALIDATION=1 \
                examples/raylib-settings/raylib-settings --self-test --require-vulkan 2>&1 \
                | tee self-test.log
              [ "''${PIPESTATUS[0]}" = 0 ]
              if grep -q "Vulkan validation error" self-test.log; then exit 1; fi
              rc=0
              examples/raylib-settings/raylib-settings --gl-test || rc=$?
              [ "$rc" = 0 ] || [ "$rc" = 77 ]
              runHook postCheck
            '';
          };
      };
      # The checks that need a GPU: on Apple silicon, through MoltenVK
      # (darwinVk), every Vulkan test (vk-moltenvk) and raylib-settings'
      # self-test on Vulkan (raylib-settings-gpu). Not in `nix flake check`
      # nor quick-check, which must pass on any builder: a build reaches the
      # GPU only where Nix's sandbox is off (macOS's default, `nix config
      # show sandbox`) on a Mac that has one. They are packages, each and
      # all together:
      #   nix build -L --no-link .#gpu-checks
      gpuChecks =
        pkgs:
        lib.optionalAttrs (pkgs.stdenv.hostPlatform.system == "aarch64-darwin") {
          vk-moltenvk = darwinVk.check pkgs;
          raylib-settings-gpu = darwinVk.raylibSettingsGpu pkgs;
        };

      # An example's web page, ready to serve from any static directory
      # (packages.first-light-web, packages.demo-web,
      # packages.afterglow-web): index.html, the single-threaded module
      # (PAGE.js and .wasm), the threaded one (PAGE-threads.js and .wasm),
      # which the page takes where it is cross-origin isolated, both with
      # SIMD, and coi-serviceworker.js, which isolates it where the server
      # does not send the headers (GitHub Pages), with its licence
      # (coi-serviceworker.LICENSE, MIT). Afterglow's has its renderer
      # worker beside it too (renderer.js, worker.js) and the single file
      # afterglow-offline.html, which also plays from file://.
      webPage =
        pkgs: page:
        let
          # One build each for all the pages.
          single = wasm pkgs { tests = false; };
          threaded = wasm pkgs {
            tests = false;
            threads = true;
          };
        in
        pkgs.runCommand "${page}-web-${version}"
          {
            meta = {
              description = "examples/${page} as a web page, single-threaded and with threads";
              license = [
                lib.licenses.zlib
                lib.licenses.mit
              ];
              platforms = supportedSystems;
            };
          }
          ''
            mkdir -p $out
            cp ${single}/${page}/* ${threaded}/${page}/* $out/
          '';

      # An example's web page (webPage) in headless Chromium, served on
      # loopback: every run of its expected.txt, its keys and its layout,
      # threaded (served cross-origin isolated, and isolated by the
      # service worker) and single-threaded (examples/PAGE/web/check-browser.mjs).
      # Afterglow's (examples/afterglow/web/check-browser.cjs): which module
      # its renderer takes, threaded and single-threaded, then the player's
      # own test (check-player.cjs) on the page both ways and on the
      # single file from file://.
      browserCheck =
        pkgs: page:
        let
          web = webPage pkgs page;
          example = lib.fileset.toSource {
            root = ./examples + "/${page}";
            fileset = ./examples + "/${page}";
          };
          check =
            if page == "afterglow" then
              "node ${example}/web/check-browser.cjs ${web} ${example}"
            else
              "node ${example}/web/check-browser.mjs ${web} ${example}/expected.txt";
        in
        pkgs.runCommand "jitterbug-browser-${page}" { nativeBuildInputs = [ pkgs.nodejs ]; } ''
          # Chromium wants a writable home and caches.
          export HOME=$TMPDIR/home XDG_CONFIG_HOME=$TMPDIR/config XDG_CACHE_HOME=$TMPDIR/cache
          # The script has its own deadlines; this is the backstop.
          timeout -k 10 ${if page == "afterglow" then "30m" else "20m"} ${check} ${pkgs.chromium}/bin/chromium
          touch $out
        '';

      # The site GitHub Pages publishes (.github/workflows/ci.yml): Afterglow
      # at its root (packages.afterglow-web) and the archipelago demo under
      # archipelago/ (packages.demo-web), each page with its own service
      # worker beside it.
      pagesSite =
        pkgs:
        pkgs.runCommand "jitterbug-pages-${version}"
          {
            meta = {
              description = "jitterbug's GitHub Pages site: Afterglow, and the demo under archipelago/";
              license = [
                lib.licenses.zlib
                lib.licenses.mit
              ];
              platforms = supportedSystems;
            };
          }
          ''
            mkdir -p $out/archipelago
            cp ${webPage pkgs "afterglow"}/* $out/
            cp ${webPage pkgs "demo"}/* $out/archipelago/
          '';

      # The whole reel, natively: every frame of every run of
      # examples/afterglow/expected.txt (the ctests sample it) at one
      # thread, and every 8th at the player's own thread counts.
      afterglowReel =
        pkgs:
        pkgs.clangStdenv.mkDerivation {
          pname = "jitterbug-afterglow-reel";
          inherit version src;
          nativeBuildInputs = [
            pkgs.cmake
            pkgs.ninja
          ];
          cmakeBuildType = "Release";
          cmakeFlags = [
            (lib.cmakeBool "JB_WERROR" true)
            (lib.cmakeBool "JB_TESTS" false)
            (lib.cmakeBool "JB_EXAMPLES" true)
            (lib.cmakeFeature "JB_VULKAN" "OFF")
          ];
          ninjaFlags = [ "afterglow-headless" ];
          doCheck = true;
          checkPhase = ''
            runHook preCheck
            # Each frame is drawn on its own, so the reel is dealt out to as
            # many processes as there are cores: every 8th frame from each
            # of the first 8.
            seq 0 7 | xargs -P $NIX_BUILD_CORES -I{} \
              examples/afterglow/afterglow-headless --threads 1 --start {} --step 8 \
                --expect ../examples/afterglow/expected.txt | tee reel-1t.log
            # Every frame of the three runs was compared.
            awk '/frames match/ { m += $2; n += $4 } END { print m " of " n; exit !(m == 6660 && n == 6660) }' reel-1t.log
            examples/afterglow/afterglow-headless --start 3 --step 8 \
              --expect ../examples/afterglow/expected.txt
            runHook postCheck
          '';
          installPhase = ''
            touch $out
          '';
        };

      # The determinism checks (docs/determinism.md) beyond the builds above.
      #
      # aarch64-linux, cross-compiled from x86-64 (with gcc, or with clang)
      # and run under QEMU user-mode emulation: the library, its tests,
      # first-light and jb-bench, every test through the emulator
      # (CMAKE_CROSSCOMPILING_EMULATOR), so no binfmt registration is
      # needed. The cross toolchains and qemu come from the binary cache.
      # nixpkgs turns doCheck off when the build machine cannot run the
      # host's programs, so the tests run in a phase of their own.
      arm64 =
        pkgs:
        { clang }:
        let
          cross = pkgs.pkgsCross.aarch64-multiplatform;
          stdenv = if clang then cross.clangStdenv else cross.stdenv;
          emulator = cross.stdenv.hostPlatform.emulator pkgs;
        in
        stdenv.mkDerivation {
          pname = "jitterbug-aarch64" + lib.optionalString clang "-clang";
          inherit version src;
          nativeBuildInputs = [
            pkgs.cmake
            pkgs.ninja
            pkgs.jq
            pkgs.file
          ];
          cmakeFlags = [
            (lib.cmakeBool "JB_WERROR" true)
            (lib.cmakeBool "JB_TESTS" true)
            (lib.cmakeBool "JB_EXAMPLES" true)
            (lib.cmakeBool "JB_TOOLS" true)
            (lib.cmakeFeature "JB_VULKAN" "OFF")
            (lib.cmakeFeature "CMAKE_CROSSCOMPILING_EMULATOR" emulator)
            (lib.cmakeFeature "JB_CONFORMANCE_FETCHED" "${conformanceLists pkgs}")
            # A probe_pty_* test without a pseudo-terminal fails here
            # rather than being skipped (the sandbox has one).
            (lib.cmakeBool "JB_REQUIRE_PTY" true)
            # Demo geometry invariants are architecture-independent and
            # tested natively; frame hashes still run bit-for-bit here.
            (lib.cmakeBool "JB_DEMO_GEOM_TESTS" false)
            (lib.cmakeBool "JB_DETERMINISM_SHORT" true)
          ];
          postBuild = ''
            # Every test runs through the emulator or is the build machine's
            # cmake; none may count on the kernel running aarch64 programs.
            ctest --show-only=json-v1 > tests.json
            jq -e --arg emu ${emulator} --arg cmake ${pkgs.cmake}/bin/cmake \
              '[.tests[] | select(.command[0] != $emu and .command[0] != $cmake) | .name]
               | if length == 0 then true else error("not run through the emulator: \(.)") end' \
              tests.json
            file tools/jb-bench/jb-bench | grep -q 'ARM aarch64'
            ${noRebless}
            # Under QEMU, some fifteen times slower than natively, without
            # the long tests that compare the build with itself (parity,
            # fuzzing, threads, tools): the stored hashes, the maths, the
            # layouts and any new test are left. The whole suite runs natively
            # on an arm64 Mac in local checks.
            ctest --output-on-failure -j $NIX_BUILD_CORES --no-tests=error -E \
              '^(parity_(depth|fuzz_(vram|draw|tex|lines|phase)).*|geom_parallel|split_fuzz|fuzz_.*|probe_.*|jb_view.*|placer|afterglow_4t|api_(projection|friendly|texture|records|inflight|debug)|.*_duplicate|demo_headless_cli|header_images)$'
          '';
          installPhase = ''
            mkdir -p $out
            cp Testing/Temporary/LastTest.log $out/
          '';
          meta = {
            description = "jitterbug for aarch64-linux, tested under QEMU";
            license = lib.licenses.zlib;
            # The host it is built for; the build machine is x86-64.
            platforms = [ "aarch64-linux" ];
          };
        };

      # The Windows x86-64 build (MinGW-w64 GCC for the UCRT, statically
      # linked, native Win32 threads): builds the full test suite, tools,
      # examples and Vulkan test programs, checks that every executable
      # imports only Windows' own DLLs, and runs the entire registered
      # test suite under Wine (CMAKE_CROSSCOMPILING_EMULATOR, no Vulkan).
      # $out/jitterbug-win is the package (tools/windows/package.sh): the
      # Vulkan test programs, their data and run.ps1, which runs them on
      # a chosen device.
      windows =
        pkgs:
        let
          cross = pkgs.pkgsCross.ucrt64;
          emulator = cross.stdenv.hostPlatform.emulator pkgs;
        in
        cross.stdenv.mkDerivation {
          pname = "jitterbug-windows-vk-tests";
          inherit version src;
          nativeBuildInputs = [
            pkgs.cmake
            pkgs.ninja
            pkgs.jq
            pkgs.file
            pkgs.glslang
          ];
          cmakeBuildType = "Release";
          cmakeFlags = [
            (lib.cmakeBool "JB_WERROR" true)
            (lib.cmakeBool "JB_TESTS" true)
            (lib.cmakeBool "JB_EXAMPLES" true)
            (lib.cmakeBool "JB_TOOLS" true)
            (lib.cmakeFeature "JB_VULKAN" "ON")
            (lib.cmakeBool "JB_VK_TEST_PROGRAMS" true)
            (lib.cmakeBool "JB_DEMO_GEOM_TESTS" false)
            (lib.cmakeBool "JB_DETERMINISM_SHORT" true)
            # Header-only, and a program run on the build machine.
            (lib.cmakeFeature "Vulkan_INCLUDE_DIR" "${pkgs.vulkan-headers}/include")
            (lib.cmakeFeature "Vulkan_GLSLANG_VALIDATOR_EXECUTABLE" "${pkgs.glslang}/bin/glslang")
            (lib.cmakeFeature "CMAKE_EXE_LINKER_FLAGS" "-static")
            (lib.cmakeFeature "CMAKE_CROSSCOMPILING_EMULATOR" emulator)
            (lib.cmakeFeature "JB_CONFORMANCE_FETCHED" "${conformanceLists pkgs}")
          ];
          postBuild = ''
            # PE32+ for x86-64, importing nothing but Windows' own DLLs
            # (the UCRT's api-ms-win-crt-*).
            for p in $(find . -name '*.exe' -not -path '*/CMakeFiles/*'); do
              file $p | grep -q 'PE32+ executable.*x86-64' || { file $p; exit 1; }
              other=$($OBJDUMP -p $p | sed -n 's/^\s*DLL Name: //p' |
                grep -viE '^(kernel32|ntdll|advapi32|api-ms-win-crt-[a-z0-9-]+)\.dll$' || true)
              [ -z "$other" ] || { echo "$p imports $other"; exit 1; }
            done
            export HOME=$TMPDIR WINEPREFIX=$TMPDIR/wine WINEDEBUG=-all
            ${emulator} wineboot --init
            ctest --show-only=json-v1 > tests.json
            # Every test runs through Wine or is the build machine's cmake.
            jq -e --arg emu ${emulator} --arg cmake ${pkgs.cmake}/bin/cmake \
              '[.tests[] | select(.command[0] != $emu and .command[0] != $cmake) | .name]
               | if length == 0 then true else error("not run through the emulator: \(.)") end' \
              tests.json
            ${noRebless}
            echo "under Wine: $(jq '.tests | length' tests.json) tests"
            ctest --output-on-failure -j $NIX_BUILD_CORES
          '';
          installPhase = ''
            runHook preInstall
            bash ../tools/windows/package.sh . .. $out
            cp Testing/Temporary/LastTest.log $out/
            runHook postInstall
          '';
          # The programs are as linked (and the Windows linker strips nothing
          # the package needs).
          dontStrip = true;
          dontFixup = true;
          meta = {
            description = "jitterbug's Vulkan test programs for Windows x86-64, and run.ps1";
            license = lib.licenses.zlib;
            # The host it is built for; the build machine is x86-64 Linux.
            platforms = [ "x86_64-windows" ];
          };
        };
      # The Windows build as two DLLs (jitterbug, jitterbug_vk), which the
      # static one above cannot show to work: that each exports exactly its
      # header's functions and jitterbug_vk imports only the pinned two from
      # the other (tests/exports.cmake, from the PE tables), that they need
      # nothing but Windows' own DLLs (libgcc linked in), and that programs
      # on them run under Wine: dll_consumer, and abi_layout, which links
      # every function. Those alone are built, not the suite. And that
      # nothing has forgotten JB_CALL, which none of those builds can show
      # (tests/abi/convention.sh; plant.sh's no-call-* must fail it).
      windowsDll =
        pkgs:
        let
          cross = pkgs.pkgsCross.ucrt64;
          programs = "test_dll_consumer test_abi_layout test_abi_layout_cxx";
          emulator = cross.stdenv.hostPlatform.emulator pkgs;
        in
        (windows pkgs).overrideAttrs (old: {
          pname = "jitterbug-windows-dll";
          cmakeFlags =
            builtins.filter (
              f: !(lib.hasInfix "CMAKE_EXE_LINKER_FLAGS" f || lib.hasInfix "JB_VK_TEST_PROGRAMS" f)
            ) old.cmakeFlags
            ++ [
              (lib.cmakeBool "BUILD_SHARED_LIBS" true)
              (lib.cmakeFeature "CMAKE_SHARED_LINKER_FLAGS" "-static-libgcc")
              (lib.cmakeFeature "CMAKE_EXE_LINKER_FLAGS" "-static-libgcc")
            ];
          ninjaFlags = "jitterbug jitterbug_vk jb_exports_import ${programs}";
          postBuild = ''
            # needs FILE DLLS: the DLLs it needs that are not Windows' own.
            needs() {
              other=$($OBJDUMP -p $1 | sed -n 's/^\s*DLL Name: //p' | sort |
                sed -E '/^(kernel32|ntdll|advapi32|api-ms-win-crt-[a-z0-9-]+)\.dll$/Id' | xargs)
              [ "$other" = "$2" ] || { echo "$1 needs '$other', expected '$2'"; exit 1; }
            }
            needs jitterbug-1.dll ""
            needs jitterbug_vk-1.dll "jitterbug-1.dll"
            needs tests/test_dll_consumer.exe "jitterbug-1.dll jitterbug_vk-1.dll"
            # The import libraries have no version.
            ls libjitterbug.dll.a libjitterbug_vk.dll.a
            export HOME=$TMPDIR WINEPREFIX=$TMPDIR/wine WINEDEBUG=-all
            # Where the programs find the DLLs.
            export WINEPATH="Z:''${PWD//\//\\}"
            ${emulator} wineboot --init
            for t in exports exports_vk exports_bites_{removed,added,import} \
                     abi_layout abi_layout_cxx dll_consumer; do
              ctest -R "^$t\$" --no-tests=error -V
            done
            # JB_CALL: said everywhere, and missed where a copy leaves it out.
            flags="-isystem ${lib.getDev cross.stdenv.cc.libc}/include
              -isystem ${pkgs.vulkan-headers}/include -I$PWD/vk_generated -I$PWD/vk_shaders"
            convention="bash ../tests/abi/convention.sh ${pkgs.clang.cc}/bin/clang"
            $convention .. $flags
            forgotten() { # forgotten BREAK TEXT
              mkdir $1
              cp -r ../include ../src ../tests $1/
              bash ../tests/abi/plant.sh $1 $1
              bash ../tests/abi/must_fail.sh 1 "$2" $convention $1 $flags
            }
            forgotten no-call-prototype 'static assertion failed.* the signature of jb_text_size'
            forgotten no-call-callback 'static assertion failed.* the signature of jb_log_fn'
            forgotten no-call-internal "incompatible function pointer types assigning to 'jbi_log_fn'"
            forgotten no-call-definition 'defined without JB_CALL: src/api/version.c:.* jb_version\('
          '';
          installPhase = ''
            mkdir -p $out
            cp *.dll *.dll.a $out/
          '';
          meta = old.meta // {
            description = "jitterbug's Windows DLLs, their exports and a program on them";
          };
        });

      # The package as a zip, with the commit it was built from in
      # build-info.txt: nix build .#windows-vk-tests gives
      # result/jitterbug-win/ and result/jitterbug-win.zip, to copy to the
      # Windows machine (powershell -ExecutionPolicy Bypass -File run.ps1).
      windowsPackage =
        pkgs:
        let
          commit = self.shortRev or self.dirtyShortRev or "unknown";
        in
        pkgs.runCommand "jitterbug-win-${version}"
          {
            nativeBuildInputs = [ pkgs.zip ];
          }
          ''
            mkdir -p $out
            cp -r ${windows pkgs}/jitterbug-win $out/
            chmod -R u+w $out
            echo "commit ${commit}" >> $out/jitterbug-win/build-info.txt
            find $out/jitterbug-win -exec touch -h -d @315532800 {} +
            (cd $out && find jitterbug-win -print | LC_ALL=C sort | zip -q -X -D -@ jitterbug-win.zip)
          '';

      # The hardware probe for the console (docs/probe.md): the MIPS I
      # build of tools/probe/probe as a PS-X EXE, by its build script, which
      # also checks the EXE's header, the memory map and the instruction set
      # (mkexe.py --check). GCC and binutils for mipsel from the binary
      # cache, unwrapped: freestanding, no C library, start files or libgcc.
      #   $out/probe.exe, probe.elf, probe.map
      probeToolchain = pkgs: [
        pkgs.pkgsCross.mipsel-linux-gnu.buildPackages.gcc.cc
        pkgs.pkgsCross.mipsel-linux-gnu.buildPackages.binutils.bintools
      ];
      probe =
        pkgs:
        pkgs.stdenvNoCC.mkDerivation {
          pname = "jitterbug-probe";
          inherit version;
          src = lib.fileset.toSource {
            root = ./.;
            fileset = lib.fileset.unions [
              ./tools/probe
              ./tests/conformance/jbc_format.h
            ];
          };
          nativeBuildInputs = probeToolchain pkgs ++ [ pkgs.python3 ];
          dontConfigure = true;
          buildPhase = ''
            runHook preBuild
            bash tools/probe/probe/psx/build.sh "$TMPDIR/probe"
            mkdir -p $out
            cp "$TMPDIR"/probe/probe.{exe,elf,map} $out/
            runHook postBuild
          '';
          dontInstall = true;
          dontFixup = true;
          meta = {
            description = "jitterbug's hardware probe, a PS-X EXE for the console";
            license = lib.licenses.zlib;
            platforms = supportedSystems;
          };
        };

      # The clang build at other optimisation levels, against the same
      # stored hashes as every build: -O0 (CMake's Debug), on the build
      # machine.
      O0 =
        pkgs:
        # Its shaders are the clang check's; the backend is built, not run.
        (jitterbug pkgs {
          vkSuite = null;
          full = false;
        }).overrideAttrs
          {
            pname = "jitterbug-O0";
            cmakeBuildType = "Debug";
          };

      # -O3 for x86-64-v3: the compiler may use CMPXCHG16B, LAHF-SAHF,
      # POPCNT, SSE3 to SSE4.2, SSSE3, AVX, AVX2, BMI1, BMI2, F16C, FMA,
      # LZCNT and MOVBE anywhere (and rely on OSXSAVE), and
      # -ffp-contract=off is what keeps fused multiply-adds out of the float
      # options (docs/determinism.md, "How the code keeps it"). The tests run
      # natively where the build machine's CPU has all of x86-64-v3, about
      # ten times faster; elsewhere under QEMU's user-mode emulation of a
      # Haswell (the oldest model QEMU has with all of it), so a pass always
      # means the suite ran. The isa test and jb-bench --check run on that
      # Haswell everywhere. Under QEMU every test goes through
      # CMAKE_CROSSCOMPILING_EMULATOR, which postBuild asserts.
      # postBuild also asserts that the isa test runs with --expect
      # x86-64-v3 (tests/isa.c: it fails unless the build was compiled for
      # x86-64-v3 and the CPU the tests see advertises and executes each of
      # its requirements, OSXSAVE through xgetbv), that each instruction it
      # claims to run is in its binary, that the library uses the 256-bit
      # AVX registers, and that it has no fused multiply-add. The Vulkan smoke test is left out (no
      # lavapipe ICD): it draws nothing and runs in the native checks.
      x86-64-v3 =
        pkgs:
        let
          qemu = "${pkgs.qemu-user}/bin/qemu-x86_64";
          emulator = "${qemu};-cpu;Haswell-v4";
        in
        # Without the AVX-512 rows, which the other checks draw with where the
        # build machine has them: here the AVX2 ones.
        (jitterbug pkgs {
          full = false;
          cflags = "-DJBI_NO_AVX512";
        }).overrideAttrs (old: {
          pname = "jitterbug-x86_64-v3";
          cmakeBuildType = "Release";
          nativeBuildInputs = old.nativeBuildInputs ++ [ pkgs.jq ];
          cmakeFlags = builtins.filter (f: !(lib.hasPrefix "-DJB_LAVAPIPE_ICD" f)) old.cmakeFlags ++ [
            (lib.cmakeFeature "CMAKE_C_FLAGS" "-march=x86-64-v3")
            (lib.cmakeFeature "JB_ISA_EXPECT" "x86-64-v3")
          ];
          # Natively where the build machine's CPU has all of x86-64-v3,
          # else every test through QEMU.
          preConfigure = ''
            v3=1
            for f in cx16 lahf_lm popcnt pni sse4_1 sse4_2 ssse3 avx avx2 bmi1 bmi2 f16c fma abm movbe; do
              grep -m1 '^flags' /proc/cpuinfo | grep -qw $f || v3=0
            done
            if [ $v3 = 0 ]; then
              cmakeFlagsArray+=("-DCMAKE_CROSSCOMPILING_EMULATOR=${emulator}")
            fi
            echo "x86-64-v3 tests: $([ $v3 = 1 ] && echo natively || echo under QEMU)"
          '';
          postBuild = ''
            ctest --show-only=json-v1 > tests.json
            [ $v3 = 1 ] || jq -e --arg emu ${qemu} --arg cmake ${pkgs.cmake}/bin/cmake \
              '[.tests[] | select((.command[0] != $emu or .command[1:3] != ["-cpu", "Haswell-v4"])
                                  and .command[0] != $cmake) | .name]
               | if length == 0 then true else error("not run through the emulator: \(.)") end' \
              tests.json
            jq -e '[.tests[] | select(.name == "isa") | .command[-2:]] == [["--expect", "x86-64-v3"]]' \
              tests.json
            # A CPU with x86-64-v3 and nothing newer runs what was built.
            ${qemu} -cpu Haswell-v4 tests/test_isa --expect x86-64-v3
            ${qemu} -cpu Haswell-v4 tools/jb-bench/jb-bench --check
            # The instructions tests/isa.c executes, one class each, are in it.
            objdump=''${OBJDUMP:-objdump}
            $objdump -d tests/test_isa > isa.dis
            for m in cmpxchg16b lahf sahf popcnt haddpd pmulld roundsd crc32 pshufb \
                     'vaddps\s.*%ymm[0-9]+' 'vpaddd\s.*%ymm[0-9]+' andn tzcnt pdep pext vcvtps2ph \
                     vcvtph2ps vfmadd231sd lzcnt movbe xgetbv; do
              grep -qE "\s$m(\s|$)" isa.dis || { echo "test_isa has no $m"; exit 1; }
            done
            # The compiler did use x86-64-v3 in the library, and fused no
            # multiply-add (-ffp-contract=off).
            $objdump -d libjitterbug.a > lib.dis
            echo "libjitterbug.a: $(grep -c '%ymm' lib.dis) instructions on ymm registers"
            grep -q '%ymm' lib.dis
            if grep -E '\svfn?m(add|sub)' lib.dis; then
              echo "libjitterbug.a has fused multiply-adds"
              exit 1
            fi
          '';
          meta = old.meta // {
            description = "jitterbug for x86-64-v3, tested";
          };
        });
    in
    {
      formatter = forAllSystems (pkgs: pkgs.nixfmt);

      packages = forAllSystems (
        pkgs:
        {
          default = jitterbug pkgs { };
          # examples/first-light in a browser, to serve from any static
          # directory (webPage): index.html, first-light.js and .wasm,
          # first-light-threads.js and .wasm, and coi-serviceworker.js.
          first-light-web = webPage pkgs "first-light";
          # examples/demo in a browser: the same with demo.js and
          # demo-threads.js.
          demo-web = webPage pkgs "demo";
          # examples/afterglow in a browser: index.html with its renderer
          # worker (renderer.js, worker.js), afterglow.js and
          # afterglow-threads.js, the service worker, and the single file
          # afterglow-offline.html.
          afterglow-web = webPage pkgs "afterglow";
          # The GitHub Pages site (.github/workflows/ci.yml): Afterglow at
          # the root, the demo under archipelago/.
          pages = pagesSite pkgs;
          # tools/jb-view with show's window (checks.jb-view).
          jb-view = jbView pkgs;
          # tools/jb-bench, Release (docs/performance.md).
          bench = bench pkgs;
          # The source release, jitterbug-VERSION.tar.gz (checks.package).
          source = sourceTarball pkgs;
          # The everyday check: a subset of checks, built in parallel by
          #   nix build -L --no-link .#quick-check -j 9 --cores 8
          # It links to the checks' own derivations, so a result is shared
          # with `nix flake check` both ways (a second run, or the full
          # check after it, builds none of these again), and `nix flake
          # check` does not build it. -j 9 starts nine members at once, of
          # the ten of an x86-64 build machine (nine elsewhere; -j 10 starts
          # all ten; a max-jobs of 1, Nix's default, or 2 would run them one
          # or two at a time); --cores 8 is each build's NIX_BUILD_CORES,
          # its compile and ctest parallelism. Measured on an x86-64 machine
          # with 8 cores and 16 threads after a change in src/ (with the
          # pre-warmed Emscripten cache already in /nix/store), before
          # jb-view joined: ~9.5 minutes, against ~24 minutes for all 21
          # checks (now 27) of `nix flake check -L`. A
          # machine with fewer cores or less memory for builds lowers -j and
          # --cores.
          # It leaves out sanitize (ASan/UBSan): the first check to add, by
          #   nix build -L --no-link .#quick-check \
          #     .#checks.x86_64-linux.sanitize -j 10 --cores 6
          # when a change touches memory handling or integer arithmetic.
          # It also leaves out shared and windows-dll (exports), O0, x86-64-v3, arm64 and
          # arm64-clang, package and package-nix, the browser pages,
          # afterglow-reel, raylib-settings and the probe: run the full check before a
          # release or tag, and when changing those. Each member, with what
          # it catches:
          quick-check = pkgs.linkFarm "jitterbug-quick-check" (
            lib.getAttrs (
              [
                # Clang with -Werror, and the whole CTest suite (the Vulkan
                # tests on lavapipe among them): one of hosted CI's
                # checks (~2.5 min standalone).
                "clang"
                # GCC's warnings, which differ from Clang's
                # (-Wmaybe-uninitialized among them), with the full CPU
                # suite and JB_VK_TEST_SUITE=HOST.
                "gcc"
                # wasm32 under Node: another target, single-threaded, with
                # SIMD.
                "wasm"
                # The same without SIMD: the scalar code every vector path
                # falls back to.
                "wasm-nosimd"
                # With threads (JB_WASM_THREADS): the multi-threaded tests
                # under Node, on the pool of Workers the pages use.
                "wasm-threads"
              ]
              # Where the recorder runs (hasRecorder; not on macOS):
              ++ lib.optionals (hasRecorder pkgs) [
                # jitterbug against psxstack's GPU on fixed seeds.
                "fuzz-diff"
                # The checked-in conformance lists (and GTE cases, below)
                # are what the pinned sources make. Seconds: the recording
                # itself is rebuilt only when tools/conformance-record
                # changes.
                "conformance-record"
              ]
              ++ [
                "gte-cases"
                # jb-view with show's window (raylib and raygui): its tests,
                # the show self-test on lavapipe and its window on Xvfb.
                "jb-view"
              ]
              # MinGW-w64's warnings and the software tests under Wine
              # (an x86-64 build machine only, as in checks).
              ++ lib.optionals pkgs.stdenv.buildPlatform.isx86_64 [ "windows" ]
            ) self.checks.${pkgs.stdenv.hostPlatform.system}
          );
        }
        # examples/raylib-settings (checks.raylib-settings).
        // {
          raylib-settings = raylibSettings pkgs;
        }
        # The hardware probe for the console (tools/probe): its MIPS cross
        # toolchain, on Linux.
        // lib.optionalAttrs pkgs.stdenv.hostPlatform.isLinux {
          probe = probe pkgs;
        }
        # The conformance lists, recorded again, with the three that are not
        # in the repository (tools/conformance-record; NOTICE.md in it).
        // lib.optionalAttrs (hasRecorder pkgs) {
          conformance-lists = conformanceLists pkgs;
        }
        # The Vulkan test programs for Windows x86-64, and run.ps1
        # (tools/windows): built on an x86-64 machine.
        // lib.optionalAttrs pkgs.stdenv.buildPlatform.isx86_64 {
          windows-vk-tests = windowsPackage pkgs;
        }
        # macOS: the MoltenVK the Vulkan tests run on (darwinVk), whose
        # share/vulkan/icd.d/MoltenVK_icd.json a build gives
        # JB_VK_TEST_ICD.
        // lib.optionalAttrs pkgs.stdenv.hostPlatform.isDarwin {
          moltenvk = darwinVk.moltenvk pkgs;
        }
        # The checks on the Mac's GPU (gpuChecks), each, and all of them.
        // gpuChecks pkgs
        // lib.optionalAttrs (gpuChecks pkgs != { }) {
          gpu-checks = pkgs.linkFarm "jitterbug-gpu-checks" (gpuChecks pkgs);
        }
      );

      # Everything `nix flake check` builds. packages.quick-check is the
      # everyday subset of these.
      checks = forAllSystems (
        pkgs:
        {
          clang = jitterbug pkgs { };
          gcc = jitterbug pkgs {
            stdenv = pkgs.gccStdenv;
            vkSuite = "HOST";
            full = false;
            # The software renderer's baseline rows (SSE2), as x86-64-v3 has
            # the AVX2 ones; the others draw with the best the CPU has.
            cflags = "-DJBI_NO_AVX512 -DJBI_NO_AVX2";
          };
          sanitize = jitterbug pkgs {
            stdenv = sanitizeStdenv pkgs;
            sanitize = true;
            # The sanitizers see the backend's C code, not the shaders nor
            # lavapipe: HOST reaches the lines FULL does, and clang has the
            # parity runs.
            vkSuite = "HOST";
            full = false;
          };
          # A shared library: its exports are exactly the header's functions
          # (tests/exports.cmake).
          shared = jitterbug pkgs {
            shared = true;
            vkSuite = "SHARED";
            full = false;
          };
          # wasm32 under Node: the library's tests and the examples' hashes
          # (tests/CMakeLists.txt says what a single-threaded build leaves out).
          wasm = wasm pkgs { tests = true; };
          # The same without WebAssembly SIMD (JB_WASM_SIMD=OFF): the scalar
          # code every vector path falls back to, against the same hashes.
          wasm-nosimd = wasm pkgs {
            tests = true;
            simd = false;
          };
          # With WebAssembly threads (JB_WASM_THREADS, as the pages'
          # threaded modules): the same tests with the multi-threaded ones
          # (determinism_threads at 1 to 16 threads among them) under Node,
          # against the same hashes.
          wasm-threads = wasm pkgs {
            tests = true;
            threads = true;
          };
          # The GTE cases are what tools/gte-cases converts from the pin.
          gte-cases = gteCasesCheck pkgs;
          # The release tarball builds and tests offline, and installs a
          # package that programs can use (tests/package).
          package = packageCheck pkgs;
          # The same through packages.default and the shared build.
          package-nix = packageNixCheck pkgs;
          # jb-view with show's window, its tests run with the window on
          # Xvfb (packages.jb-view; on macOS with no window server, the
          # window test skipped).
          jb-view = jbView pkgs;
        }
        # A program built against the baseline release (inputs.abi-baseline)
        # keeps running with this tree's shared libraries: their ABI
        # compared, and an old program run with them. x86-64 Linux.
        // lib.optionalAttrs (pkgs.stdenv.hostPlatform.system == "x86_64-linux") {
          abi = abiCheck pkgs;
          old-binary = oldBinaryCheck pkgs;
        }
        # Linux: Chromium, and lavapipe.
        // lib.optionalAttrs pkgs.stdenv.hostPlatform.isLinux {
          # The web pages in headless Chromium (not in hosted CI).
          browser-first-light = browserCheck pkgs "first-light";
          browser-demo = browserCheck pkgs "demo";
          browser-afterglow = browserCheck pkgs "afterglow";
        }
        // {
          # examples/raylib-settings built, and its settings layer tested
          # (packages.raylib-settings): on lavapipe; on macOS on the
          # software backend (its Vulkan run is gpuChecks').
          raylib-settings = raylibSettings pkgs;
        }
        // lib.optionalAttrs (hasRecorder pkgs) {
          # The conformance lists are what the recorder makes from the pinned
          # sources (tools/conformance-record).
          conformance-record = conformanceRecordCheck pkgs;
          # jitterbug against psxstack's GPU (tools/fuzz-diff).
          fuzz-diff = fuzzDiffCheck pkgs;
        }
        # Determinism (docs/determinism.md): other optimisation levels;
        # x86-64-v3 and arm64 only on an x86-64 build machine, which builds
        # them (arm64 cross-compiled) and runs their tests under QEMU (an
        # aarch64 one runs the checks above natively).
        // {
          O0 = O0 pkgs;
          # Every frame of the Afterglow reel natively (the ctests sample it).
          afterglow-reel = afterglowReel pkgs;
        }
        // lib.optionalAttrs pkgs.stdenv.buildPlatform.isx86_64 {
          x86-64-v3 = x86-64-v3 pkgs;
          arm64 = arm64 pkgs { clang = false; };
          arm64-clang = arm64 pkgs { clang = true; };
          # The probe's MIPS build (tools/probe), so that it cannot rot: on
          # x86-64, where the cross toolchain is in the binary cache.
          probe = probe pkgs;
          # The Windows build (tools/windows), its software tests under
          # Wine.
          windows = windows pkgs;
          # The Windows DLLs: their exports, and a program on them.
          windows-dll = windowsDll pkgs;
        }
      );

      # On macOS: lldb for gdb, no lavapipe nor probe toolchain (Linux's),
      # and the Vulkan tests on the Mac's GPU through MoltenVK (darwinVk).
      devShells = forAllSystems (pkgs: {
        default = pkgs.mkShell (
          {
            packages = [
              pkgs.cmake
              pkgs.ninja
              pkgs.pkg-config
              pkgs.clang
              pkgs.clang-tools
              pkgs.lld
              (if pkgs.stdenv.hostPlatform.isLinux then pkgs.gdb else pkgs.lldb)
              pkgs.python3
              pkgs.sdl3
              # examples/raylib-settings: raylib, and raygui (header-only).
              pkgs.raylib
              pkgs.raygui
              # The web builds (examples/first-light/web, examples/demo/web)
              # and their tests.
              pkgs.emscripten
              pkgs.nodejs
              # The Vulkan backend (src/vk): headers, the loader its tests
              # open, glslang for its shaders, the validation layer its tests
              # run with, and tools to look at devices and SPIR-V.
              pkgs.vulkan-headers
              pkgs.vulkan-loader
              pkgs.spirv-cross
              pkgs.glslang
              pkgs.vulkan-validation-layers
              pkgs.vulkan-tools
            ]
            # The hardware probe's MIPS build (tools/probe/probe/psx/build.sh).
            ++ lib.optionals pkgs.stdenv.hostPlatform.isLinux (probeToolchain pkgs);
            # CMake reads these and runs the Vulkan tests on lavapipe, with
            # the validation layer.
            JB_VK_LAYER_PATH = validationLayers pkgs;
          }
          // lib.optionalAttrs pkgs.stdenv.hostPlatform.isLinux {
            JB_LAVAPIPE_ICD = lavapipeIcd pkgs;
          }
          // lib.optionalAttrs pkgs.stdenv.hostPlatform.isDarwin {
            JB_VK_TEST_DEVICE = "Apple";
            JB_VK_TEST_ICD = darwinVk.icd pkgs;
          }
        );
      });
    };
}
