// Translate every shader found in the given files; write them as <out>/<n>.spv for spirv-val.
#include "dxbc.h"
#include <set>
#include <stdio.h>
#include <string.h>
int main(int argc, char** argv) {
    if (argc < 3) return fprintf(stderr, "usage: dxbc_test <out folder> <files with shaders>...\n"), 2;
    std::set<std::string> seen; int bad = 0;
    for (int k = 2; k < argc; k++) {
        FILE* f = fopen(argv[k], "rb"); if (!f) return perror(argv[k]), 2;
        std::string d; char b[65536]; for (size_t n; (n = fread(b, 1, sizeof b, f));) d.append(b, n);
        fclose(f);
        for (size_t p = 0; (p = d.find("DXBC", p)) != d.npos;) {
            uint32_t n = 0; if (p + 32 > d.size()) break;
            memcpy(&n, &d[p + 24], 4); if (n < 32 || p + n > d.size()) { p += 4; continue; }
            std::string s = d.substr(p, n); p += n; if (!seen.insert(s).second) continue;
            ShaderInfo i; std::vector<uint32_t> o; std::string e; int id = (int)seen.size() - 1;
            if (!dxbc_to_spirv((const uint8_t*)s.data(), n, i, o, e)) { printf("shader %d: %s\n", id, e.c_str()); bad++; continue; }
            f = fopen((std::string(argv[1]) + "/" + std::to_string(id) + ".spv").c_str(), "wb"); if (!f) return perror(argv[1]), 2;
            fwrite(o.data(), 4, o.size(), f); fclose(f);
        }
    }
    printf("%zu shaders, %d not translated\n", seen.size(), bad); return bad != 0;
}
