#!/usr/bin/env python3
# glsl2cpp.py - one of NG's compute shaders as C++, so that a host test runs the shader's own source on the PC
# (tests/host/glsl.hpp has the types and functions; tests/host/motion_test.cpp the scenes).
# SPDX-License-Identifier: GPL-3.0-or-later
#
#   glsl2cpp.py <shader.comp> <pass name> <out.cpp> [-DNAME[=VALUE] ...]
#
# The shader is taken as it is: its #include lines inlined (from its own folder, then shaders/common), its comments
# dropped, and only these changed, each by a fixed rule:
#   - the bindings become plain variables: a uniform block a struct, a buffer a pointer (its array with a length or
#     without: the test gives the memory), a sampler or an image the types of glsl.hpp; the workgroup size line goes;
#   - out / inout parameters become references, array constructors braces, float literals single precision
#     (1.0 -> 1.0f), the swizzles .xy .rgb .xyz calls;
#   - main() is main_(), and run(env, w, h) at the end binds the pass from an Env and runs main_() once for each
#     invocation in rows.
# Anything else in the source is compiled as C++: a construct this tool does not know fails the build, it is never
# guessed. The C preprocessor handles #define / #if as the shader compiler does.
import os
import re
import sys


def inline(path, dirs, seen_stack):
    out = []
    with open(path) as f:
        for line in f:
            m = re.match(r'\s*#\s*include\s+"([^"]+)"', line)
            if m:
                name = m.group(1)
                for d in [os.path.dirname(path)] + dirs:
                    cand = os.path.join(d, name)
                    if os.path.exists(cand):
                        break
                else:
                    sys.exit("glsl2cpp: %s: include %s not found" % (path, name))
                if cand in seen_stack:
                    sys.exit("glsl2cpp: include loop at %s" % cand)
                out.append(inline(cand, dirs, seen_stack + [cand]))
                continue
            if re.match(r'\s*#\s*(version|extension)\b', line):
                continue
            out.append(line)
    return "".join(out)


def strip_comments(src):
    src = re.sub(r'/\*.*?\*/', lambda m: "\n" * m.group(0).count("\n"), src, flags=re.S)
    return re.sub(r'//[^\n]*', '', src)


def braces_for_array_constructors(src):
    out, i = [], 0
    pat = re.compile(r'\b(?:int|uint|float|ivec2|ivec4|vec2|vec3|vec4)\s*\[\s*\d*\s*\]\s*\(')
    while True:
        m = pat.search(src, i)
        if not m:
            out.append(src[i:])
            return "".join(out)
        out.append(src[i:m.start()])
        depth, j = 1, m.end()
        while depth:
            if j >= len(src):
                sys.exit("glsl2cpp: unbalanced array constructor")
            depth += {'(': 1, ')': -1}.get(src[j], 0)
            j += 1
        out.append("{" + src[m.end():j - 1] + "}")
        i = j


def main():
    if len(sys.argv) < 4:
        sys.exit("usage: glsl2cpp.py <shader.comp> <pass name> <out.cpp> [-DNAME[=VALUE] ...] [-I<folder> ...]")
    path, name, out_path = sys.argv[1], sys.argv[2], sys.argv[3]
    defines, more = [], []
    for a in sys.argv[4:]:
        if a.startswith("-I"):  # one more folder for #include (the generated ng_switches.glsl's)
            more.append(a[2:])
            continue
        if not a.startswith("-D"):
            sys.exit("glsl2cpp: unknown argument " + a)
        k, _, v = a[2:].partition("=")
        defines.append("#define %s %s\n" % (k, v or "1"))
    here = os.path.dirname(os.path.abspath(path))
    dirs = [here, os.path.join(here, "..", "common")] + more
    src = strip_comments(inline(path, dirs, [path]))

    blocks, buffers, samplers, images = [], [], [], []

    def block(m):
        blocks.append((m.group(1), m.group(3)))
        return "struct %s {%s};\n%s %s;\n#define NG_HAS_%s\n" % (m.group(1), m.group(2), m.group(1), m.group(3), m.group(3))
    src = re.sub(r'layout\s*\([^)]*\)\s*uniform\s+(\w+)\s*\{(.*?)\}\s*(\w+)\s*;', block, src, flags=re.S)

    def buffer(m):
        buffers.append((m.group(1), m.group(4), m.group(3)))
        return "struct %s_t { %s *%s; };\n%s_t %s;\n#define NG_HAS_%s\n" % (m.group(1), m.group(2), m.group(3), m.group(1),
                                                                         m.group(4), m.group(4))
    src = re.sub(r'layout\s*\([^)]*\)\s*(?:\w+\s+)*?buffer\s+(\w+)\s*\{\s*(\w+)\s+(\w+)\s*\[\s*\d*\s*\]\s*;\s*\}\s*(\w+)\s*;',
                 buffer, src, flags=re.S)

    def sampler(m):
        samplers.append(m.group(1))
        return "sampler2D %s;\n#define NG_HAS_%s\n" % (m.group(1), m.group(1))
    src = re.sub(r'layout\s*\([^)]*\)\s*uniform\s+sampler2D\s+(\w+)\s*;', sampler, src)

    def image(m):
        images.append(m.group(1))
        return "image2D %s;\n#define NG_HAS_%s\n" % (m.group(1), m.group(1))
    src = re.sub(r'layout\s*\([^)]*\)\s*uniform\s+(?:readonly\s+|writeonly\s+)*image2D\s+(\w+)\s*;', image, src)
    src = re.sub(r'layout\s*\([^)]*\)\s*in\s*;', '', src)
    if re.search(r'\blayout\s*\(', src):
        sys.exit("glsl2cpp: %s: a binding this tool does not know: %s" % (path, re.search(r'\blayout\s*\([^;]*;', src).group(0)))

    src = braces_for_array_constructors(src)
    src = re.sub(r'\b(inout|out)\s+(\w+)\s+(\w+)\s*(?=[,)])', r'\2 &\3', src)
    src = re.sub(r'([(,]\s*)in\s+(?=\w+\s+\w+\s*[,)])', r'\1', src)
    src = re.sub(r'(?<![\w.])(\d+\.\d*(?:[eE][+-]?\d+)?|\.\d+(?:[eE][+-]?\d+)?|\d+[eE][+-]?\d+)(?![\w.])', r'\1f', src)
    src = re.sub(r'\.(rgb|xyz|xy)\b', r'.\1()', src)
    src = re.sub(r'\bvoid\s+main\s*\(\s*\)', 'void main_()', src)

    # each binding only where the preprocessor kept its declaration (NG_HAS_<name>, defined beside it)
    glue = ["void run(Env &env, int w, int h)", "{"]
    for b, var in blocks:
        glue.append("#ifdef NG_HAS_%s" % var)
        glue.append('    if (env.%s_size != sizeof %s) { __builtin_printf("FAIL glsl2cpp: %s is %%zu bytes here\\n", sizeof %s); __builtin_abort(); }'
                    % (b, var, b, var))
        glue.append("    std::memcpy(&%s, env.%s, sizeof %s);" % (var, b, var))
        glue.append("#endif")
    for b, var, member in buffers:
        glue += ["#ifdef NG_HAS_%s" % var, "    %s.%s = env.%s;" % (var, member, b), "#endif"]
    for v in samplers + images:
        glue += ["#ifdef NG_HAS_%s" % v, "    %s = env.%s;" % (v, v), "#endif"]
    glue += ["    for (int y = env.y0; y < h; y++)", "        for (int x = env.x0; x < w; x++) {",
             "            gl_GlobalInvocationID = uvec3((uint)x, (uint)y, 0u);", "            main_();", "        }", "}"]

    with open(out_path, "w") as f:
        f.write("// generated by tools/glsl2cpp.py from %s - do not edit\n" % os.path.relpath(path))
        f.write('#include "glsl.hpp"\n')
        f.write("namespace glsl {\nnamespace %s {\n" % name)
        f.write("uvec3 gl_GlobalInvocationID;\n")
        f.write("".join(defines))
        f.write(src)
        f.write("\n" + "\n".join(glue) + "\n")
        f.write("} // namespace %s\n} // namespace glsl\n" % name)


if __name__ == "__main__":
    main()
