# The sources engine/CMakeLists.txt would otherwise git-clone while configuring,
# at the same tags, pinned by hash.
{ pkgs }:
let
  github = owner: repo: tag: hash: pkgs.fetchzip {
    url = "https://github.com/${owner}/${repo}/archive/refs/tags/${tag}.tar.gz";
    inherit hash;
  };
  juce       = github "juce-framework" "JUCE" "8.0.6" "sha256-uwZVBrvb5O9LEh00y93UeEu4u4rd+tLRCdQdxsMpXNg=";
  rubberband = github "breakfastquay" "rubberband" "v4.0.0" "sha256-TjW+Op750ZzPVD3c/ybyYGM0G65nK5JgMBr/MMsQ8kw=";
  world      = github "mmorise" "World" "v1.0.1" "sha256-PdPwBDKDUPbsjL/+v3zgOdJKMQrE5en4ZEdJ4BS8lFg=";
  xxhash     = github "Cyan4973" "xxHash" "v0.8.2" "sha256-kofPs01jb189LUjYHHt+KxDifZQWl0Hm779711mvWtI=";
in {
  cmakeFlags = pkgs.lib.concatStringsSep " " [
    "-DFETCHCONTENT_FULLY_DISCONNECTED=ON"
    "-DFETCHCONTENT_SOURCE_DIR_JUCE=${juce}"
    "-DFETCHCONTENT_SOURCE_DIR_RUBBERBAND_SRC=${rubberband}"
    "-DFETCHCONTENT_SOURCE_DIR_WORLD_SRC=${world}"
    "-DFETCHCONTENT_SOURCE_DIR_XXHASH_SRC=${xxhash}"
  ];
}
