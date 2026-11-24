#include "ASMInstruction.hpp"
#include "CodeGen.hpp"
#include "Module.hpp"

#include <iostream>
#include <memory>
#include <unordered_map>

void translate_main(CodeGen *codegen); // 将 main 函数翻译为汇编代码

int main() {
    auto *module = new Module();
    auto *codegen = new CodeGen(module);

    // 告诉汇编器将汇编放到代码段
    codegen->append_inst(".text", ASMInstruction::Atrribute);

    translate_main(codegen);

    std::cout << codegen->print();
    delete codegen;
    delete module;
    return 0;
}

void translate_main(CodeGen *codegen) {
    std::unordered_map<std::string, int> offset_map;

    /* 声明 main 函数 */
    codegen->append_inst(".globl main", ASMInstruction::Atrribute);
    codegen->append_inst(".type main, @function", ASMInstruction::Atrribute);

    /* main 函数开始 */
    codegen->append_inst("main", ASMInstruction::Label); // main 函数标签

    /* main 函数的 Prologue (序言) */
    // 先分配 16 字节对齐的栈帧，再保存 $ra 和 $fp。
    codegen->append_inst("addi.d $sp, $sp, -48");
    codegen->append_inst("st.d $ra, $sp, 40");
    codegen->append_inst("st.d $fp, $sp, 32");
    codegen->append_inst("addi.d $fp, $sp, 48");

    /* main 函数的 label_entry */
    codegen->append_inst(".main_label_entry", ASMInstruction::Label);

    /* %op0 = alloca float */
    // 在汇编中写入注释, 方便 debug
    codegen->append_inst("%op0 = alloca float", ASMInstruction::Comment);
    // 将浮点数的地址写入 %op0 对应的内存空间中
    offset_map["%op0"] = -24;
    offset_map["*%op0"] = -28;
    codegen->append_inst("addi.d",
                         {"$t0", "$fp", std::to_string(offset_map["*%op0"])});
    codegen->append_inst("st.d",
                         {"$t0", "$fp", std::to_string(offset_map["%op0"])});

    /* store float 0x40091eb860000000, float* %op0 */
    codegen->append_inst("store float 0x40091eb860000000, float* %op0",
                         ASMInstruction::Comment);
    // 将 3.14 (0x4048f5c3) 写入 %op0 指向的内存空间中
    // 获得 %op0 的值
    codegen->append_inst("ld.d",
                         {"$t0", "$fp", std::to_string(offset_map["%op0"])});
    codegen->append_inst("li.w $t1, 0x4048f5c3");
    codegen->append_inst("st.w $t1, $t0, 0");

    /* %op1 = load float, float* %op0 */
    codegen->append_inst("%op1 = load float, float* %op0",
                         ASMInstruction::Comment);
    // 从 %op0 指向的内存读取浮点数，再写入 %op1 的栈槽。
    offset_map["%op1"] = -32;
    codegen->append_inst("ld.d",
                         {"$t0", "$fp", std::to_string(offset_map["%op0"])});
    codegen->append_inst("fld.s $ft0, $t0, 0");
    codegen->append_inst("fst.s",
                         {"$ft0", "$fp", std::to_string(offset_map["%op1"])});

    /* %op2 = fptosi float %op1 to i32 */
    codegen->append_inst("%op2 = fptosi float %op1 to i32",
                         ASMInstruction::Comment);
    offset_map["%op2"] = -36;
    codegen->append_inst("fld.s",
                         {"$ft0", "$fp", std::to_string(offset_map["%op1"])});
    codegen->append_inst("ftintrz.w.s $ft0, $ft0");
    codegen->append_inst("movfr2gr.s $t0, $ft0");
    codegen->append_inst("st.w",
                         {"$t0", "$fp", std::to_string(offset_map["%op2"])});

    /* ret i32 %op2 */
    codegen->append_inst("ret i32 %op2", ASMInstruction::Comment);
    codegen->append_inst("ld.w",
                         {"$a0", "$fp", std::to_string(offset_map["%op2"])});
    codegen->append_inst("b main_exit");

    /* main 函数的 Epilogue (收尾) */
    codegen->append_inst("main_exit", ASMInstruction::Label);
    // 在释放栈帧之前恢复保存的寄存器。
    codegen->append_inst("ld.d $ra, $sp, 40");
    codegen->append_inst("ld.d $fp, $sp, 32");
    codegen->append_inst("addi.d $sp, $sp, 48");
    codegen->append_inst("jr $ra");
}
