/***************************************************************************
 *   Copyright (C) 2020 PCSX-Redux authors                                 *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program; if not, write to the                         *
 *   Free Software Foundation, Inc.,                                       *
 *   51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.           *
 ***************************************************************************/

#include <stdint.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "main/main.h"

// Loading an executable with -loadexe happens when the CPU reaches the shell, at 0x80030000.
// By then, the dynarec has already compiled the first block of the shell. If the executable
// overwrites that address, the old block must not run anymore. These executables have a branch
// or a call right before 0x80030000, so that a new block starts exactly there.

namespace {

constexpr uint32_t c_base = 0x8002fff0;

const std::vector<uint32_t> c_branchNotTaken = {
    0x3c081f80,  // 8002fff0: lui   $t0, 0x1f80
    0x35082082,  // 8002fff4: ori   $t0, 0x2082      ; exit code register in test mode
    0x17bd0005,  // 8002fff8: bne   $sp, $sp, 80030010
    0x00000000,  // 8002fffc: nop
    0xa5000000,  // 80030000: sh    $0, 0($t0)       ; success
    0x1000ffff,  // 80030004: b     .
    0x00000000,  // 80030008: nop
    0x00000000,  // 8003000c: nop
    0x24090002,  // 80030010: li    $t1, 2
    0xa5090000,  // 80030014: sh    $t1, 0($t0)      ; failure
    0x1000ffff,  // 80030018: b     .
    0x00000000,  // 8003001c: nop
};

const std::vector<uint32_t> c_returnFromCall = {
    0x3c081f80,  // 8002fff0: lui   $t0, 0x1f80
    0x35082082,  // 8002fff4: ori   $t0, 0x2082
    0x0c00c004,  // 8002fff8: jal   80030010
    0x00000000,  // 8002fffc: nop
    0xa5000000,  // 80030000: sh    $0, 0($t0)       ; success
    0x1000ffff,  // 80030004: b     .
    0x00000000,  // 80030008: nop
    0x00000000,  // 8003000c: nop
    0x03e00008,  // 80030010: jr    $ra
    0x00000000,  // 80030014: nop
};

int runExe(const char* name, const char* cpu, const std::vector<uint32_t>& code) {
    std::vector<uint8_t> exe(2048 + 2048, 0);
    auto write32 = [&exe](size_t offset, uint32_t value) {
        for (unsigned i = 0; i < 4; i++) exe[offset + i] = uint8_t(value >> (i * 8));
    };
    const std::string magic = "PS-X EXE";
    std::copy(magic.begin(), magic.end(), exe.begin());
    write32(0x10, c_base);      // pc
    write32(0x18, c_base);      // destination
    write32(0x1c, 2048);        // size
    write32(0x30, 0x801fff00);  // sp
    for (size_t i = 0; i < code.size(); i++) write32(2048 + i * 4, code[i]);

    const auto path = (std::filesystem::temp_directory_path() / (std::string(name) + cpu + ".ps-exe")).string();
    {
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(exe.data()), exe.size());
    }
    // Running the wrong code may never reach the exit register, so give up after a while.
    MainInvoker invoker("-no-ui", "-run", "-bios", "src/mips/openbios/openbios.bin", "-testmode", cpu, "-loadexe",
                        path.c_str(), "-exec",
                        "local frames = 0; exeLoadWatchdog = PCSX.Events.createEventListener('GPU::Vsync', function() "
                        "frames = frames + 1; if frames > 1200 then PCSX.quit(9) end end)");
    const int ret = invoker.invoke();
    std::filesystem::remove(path);
    return ret;
}

}  // namespace

TEST(ExeLoadOverShell, BranchInterpreter) { EXPECT_EQ(runExe("branch", "-interpreter", c_branchNotTaken), 0); }
TEST(ExeLoadOverShell, BranchDynarec) { EXPECT_EQ(runExe("branch", "-dynarec", c_branchNotTaken), 0); }
TEST(ExeLoadOverShell, CallInterpreter) { EXPECT_EQ(runExe("call", "-interpreter", c_returnFromCall), 0); }
TEST(ExeLoadOverShell, CallDynarec) { EXPECT_EQ(runExe("call", "-dynarec", c_returnFromCall), 0); }
