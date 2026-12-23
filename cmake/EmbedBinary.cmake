# Turn a binary file into a C source with a byte array and a size.
# Usage: embed_binary(<input file> <symbol name> <output .c>)
# Runs at configure time and again whenever the input file changes.
function(embed_binary INPUT SYMBOL OUTPUT)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${INPUT}")
  file(READ "${INPUT}" HEX HEX)
  string(LENGTH "${HEX}" HEXLEN)
  math(EXPR SIZE "${HEXLEN} / 2")
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," BYTES "${HEX}")
  file(WRITE "${OUTPUT}"
    "/* Generated from ${INPUT}. Do not edit. */\n"
    "__attribute__((aligned(16))) const unsigned char ${SYMBOL}[] = {${BYTES}};\n"
    "const unsigned int ${SYMBOL}_size = ${SIZE};\n")
endfunction()
