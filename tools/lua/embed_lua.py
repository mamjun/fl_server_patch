"""Emit embedded Lua with diagnostic sections removed by the C++ preprocessor."""


def emit_lua(name: str, text: str, delimiter: str) -> str:
    if f'){delimiter}"' in text:
        raise ValueError(f"{name}: raw-string delimiter collision")
    result = [f'inline constexpr char {name}[]=R"{delimiter}(']
    debug = False
    for line in text.splitlines(keepends=True):
        marker = line.strip()
        if marker == "-- FL_DEBUG_BEGIN":
            if debug:
                raise ValueError(f"{name}: nested diagnostic section")
            result.append(f'){delimiter}"\n#if FL_SERVER_PATCH_DIAGNOSTICS\nR"{delimiter}(')
            debug = True
        elif marker == "-- FL_DEBUG_END":
            if not debug:
                raise ValueError(f"{name}: unmatched diagnostic section end")
            result.append(f'){delimiter}"\n#endif\nR"{delimiter}(')
            debug = False
        else:
            result.append(line)
    if debug:
        raise ValueError(f"{name}: unclosed diagnostic section")
    result.append(f'){delimiter}";')
    return "".join(result)
