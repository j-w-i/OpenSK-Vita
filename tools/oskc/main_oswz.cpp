// osk-oswz: packs runtime menu paks (.oswf -> .oswz, osk/oswz.h). The game takes NAME.oswz before NAME.oswf.
//   osk-oswz <out-dir> <menu.oswf>...
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

#include <osk/oswz.h>

#include "oswz.h"

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: osk-oswz <out-dir> <menu.oswf>...\n");
        return 2;
    }
    for (int i = 2; i < argc; i++) {
        std::ifstream f(argv[i], std::ios::binary);
        std::vector<u8> raw((std::istreambuf_iterator<char>(f)), {});
        std::string name = argv[i];
        name = name.substr(name.find_last_of("/\\") + 1);
        const size_t dot = name.rfind(".oswf");
        if (raw.empty() || dot == std::string::npos) {
            fprintf(stderr, "osk-oswz: %s: no menu\n", argv[i]);
            return 1;
        }
        const std::vector<u8> z = oswz_pack(raw);
        std::vector<u8> back(raw.size());
        if (!osk_lz4_unpack(z.data() + sizeof(OskOswzHeader), (u32)(z.size() - sizeof(OskOswzHeader)), back.data(), (u32)back.size()) || back != raw) {
            fprintf(stderr, "osk-oswz: %s does not unpack to itself\n", argv[i]);
            return 1;
        }
        const std::string out = std::string(argv[1]) + "/" + name.substr(0, dot) + ".oswz";
        std::ofstream o(out, std::ios::binary);
        o.write((const char *)z.data(), (std::streamsize)z.size());
        if (!o.flush()) {
            fprintf(stderr, "osk-oswz: cannot write %s\n", out.c_str());
            return 1;
        }
        printf("%s: %zu -> %zu\n", name.c_str(), raw.size(), z.size());
    }
    return 0;
}
