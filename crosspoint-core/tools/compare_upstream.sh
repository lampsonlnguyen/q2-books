#!/usr/bin/env bash
# Compares Books' EPUB engine with pristine CrossPoint, page by page and pixel
# for pixel, with one font and the same settings (tests/upstream_compare.cpp).
#   compare_upstream.sh <CrossPoint checkout> <host build folder> BOOK.epub...
# The checkout is the revision fetch-upstream.sh pins. A difference is printed,
# not judged: docs/upstream-comparison.md lists the ones expected, and why.
set -euo pipefail
core="$(cd "$(dirname "$0")/.." && pwd)"
up="$1/lib"; build="$(cd "$2" && pwd)"; shift 2
work="$build/upstream-compare"; mkdir -p "$work"
flags="-std=gnu++20 -O2 -DBOOKS_LINUX=1 -w -include cassert -include $core/platform/posix/ArduinoCompat.h"
# One source layout for both: Books' lib, with CrossPoint's own files laid over
# it for the second. What stays Books' there is what CrossPoint has no Linux
# version of: the ZIP, metadata and platform code, none of which lays out text.
rm -rf "$work/lib-crosspoint"
cp -r "$core/lib" "$work/lib-crosspoint"
rm -f "$work/lib-crosspoint"/EpdFont/ComplexShaper.*
cp -r "$up/Epub/Epub/." "$work/lib-crosspoint/Epub/"
cp -r "$up/Epub/Epub/." "$work/lib-crosspoint/Epub/Epub/"
for part in EpdFont GfxRenderer Utf8 MiniBidi; do cp -r "$up/$part/." "$work/lib-crosspoint/$part/"; done
# Books' own metadata pair, matched to its Epub class.
for file in Epub/BookMetadataCache.cpp Epub/BookMetadataCache.h parsers/ContentOpfParser.cpp parsers/ContentOpfParser.h \
    parsers/TocNavParser.cpp parsers/TocNavParser.h parsers/TocNcxParser.cpp parsers/TocNcxParser.h; do
  cp "$core/lib/Epub/$file" "$work/lib-crosspoint/Epub/$file"
done
# An ESP32 heap report the Linux platform layer does not have.
sed -i 's/ESP\.restart()/abort()/; s/\bheap\.restart\b/0/' "$work/lib-crosspoint/GfxRenderer/GfxRenderer.cpp"
# Its include path assumes CrossPoint's own folder depth.
sed -i "s|\"../../../../src/fontIds.h\"|\"$up/../src/fontIds.h\"|" "$work/lib-crosspoint"/Epub/blocks/*.cpp
build_one() {
  local out="$1" lib="$2" objects="$work/$1.d"; shift 2
  local engine="$lib/Epub"
  mkdir -p "$objects"
  local inc="-I$lib -I$engine -I$engine/Epub -I$engine/parsers -I$engine/blocks -I$engine/css -I$lib/EpdFont -I$lib/EpdFont/scripts -I$lib/OtShaper -I$lib/GfxRenderer -I$lib/Utf8 -I$lib/MiniBidi -I$lib/Memory -I$lib/Serialization -I$lib/XmlParserUtils -I$lib/ZipFile -I$core/reader -I$core/platform/posix -I$core/platform/q2"
  local file object
  for file in "$core/tests/upstream_compare.cpp" \
      "$engine"/{Section,ParsedText,Page,WordStore,CjkBreaks,htmlEntities}.cpp \
      "$engine"/{blocks/TextBlock,blocks/ImageBlock,css/CssParser,parsers/ChapterHtmlSlimParser}.cpp \
      "$engine"/hyphenation/{Hyphenator,HyphenationCommon,LanguageRegistry,LiangHyphenation}.cpp \
      "$engine"/converters/ImageDimsProbe.cpp "$engine"/Epub/BookMetadataCache.cpp \
      "$engine"/parsers/{ContainerParser,ContentOpfParser,TocNavParser,TocNcxParser}.cpp \
      "$lib"/GfxRenderer/{GfxRenderer,Bitmap,BitmapHelpers,FontCacheManager}.cpp \
      "$lib"/EpdFont/{EpdFont,EpdFontFamily,FontDecompressor,SdCardFont}.cpp \
      "$lib"/Memory/BuildScratch.cpp "$lib"/MiniBidi/BidiUtils.cpp "$lib"/Utf8/Utf8.cpp "$lib"/ZipFile/ZipFile.cpp \
      "$core"/platform/posix/{EpubRuntime,ImageDecoderFactory,HalDisplay,InflateStream}.cpp \
      "$core"/platform/q2/Q2Framebuffer.cpp "$@"; do
    [[ -f "$file" ]] || { echo "missing $file" >&2; exit 1; }
    object="$objects/$(echo "$file" | cksum | cut -d' ' -f1).o"
    [[ "$object" -nt "$file" ]] || echo "$file $object"
  done | xargs -r -P "$(nproc)" -L1 bash -c 'g++ '"$flags $inc"' -c "$0" -o "$1"'
  gcc -O2 -w -I"$lib/MiniBidi" -c "$lib/MiniBidi/minibidi.c" -o "$objects/minibidi.o"
  gcc -O2 -w -I"$core/platform/posix" -c "$core/platform/posix/FontAlloc.c" -o "$objects/fontalloc.o"
  gcc -O2 -w -c "$core/reader/JpegPreview.c" -o "$objects/jpeg.o"
  g++ "$objects"/*.o -o "$work/$out" -lexpat -lz -ljpeg
}
build_one books "$core/lib" "$core"/lib/EpdFont/ComplexShaper.cpp "$core"/lib/Utf8/IndicReorder.cpp \
  "$core"/lib/OtShaper/*.cpp "$core"/platform/posix/FlashBlobCache.cpp
build_one crosspoint "$work/lib-crosspoint"
status=0
for book in "$@"; do
  "$work/books" "$book" 2>/dev/null | grep '^[0-9]' > "$work/a" || true
  "$work/crosspoint" "$book" 2>/dev/null | grep '^[0-9]' > "$work/b" || true
  pages=$(wc -l < "$work/b"); same=$(comm -12 <(sort "$work/a") <(sort "$work/b") | wc -l)
  printf '%-44s Books %4d pages, CrossPoint %4d, identical %4d%s\n' "$(basename "$book")" "$(wc -l < "$work/a")" \
    "$pages" "$same" "$(cmp -s "$work/a" "$work/b" || echo "  first difference: $(diff "$work/b" "$work/a" | grep -m1 '^[<>]' | cut -d' ' -f2-3)")"
  cmp -s "$work/a" "$work/b" || status=1
done
exit $status
