#include "CodeGen.hpp"

#include "CodeGenUtil.hpp"

#include <cstring>
#include <utility>

namespace {
unsigned type_alignment(const Type *type) {
    while (type->is_array_type()) {
        type = type->get_array_element_type();
    }
    return type->get_size();
}

const char *integer_width(const Type *type) {
    if (type->is_int1_type())
        return BYTE;
    if (type->is_int32_type())
        return WORD;
    assert(type->is_pointer_type());
    return DOUBLE;
}

struct ArgRegisters {
    unsigned greg = 0;
    unsigned freg = 0;

    std::pair<bool, unsigned> next(const Type *type) {
        if (type->is_float_type() && freg < 8)
            return {true, freg++};
        if (greg == 8)
            throw not_implemented_error{"stack-passed argument"};
        return {false, greg++};
    }
};
} // namespace

void CodeGen::allocate() {
    unsigned offset = PROLOGUE_OFFSET_BASE;
    auto reserve = [&](const Type *type) {
        offset = ALIGN(offset + type->get_size(), type_alignment(type));
        return -static_cast<int>(offset);
    };

    for (auto &arg : context.func->get_args()) {
        context.offset_map[&arg] = reserve(arg.get_type());
    }
    for (auto &bb : context.func->get_basic_blocks()) {
        for (auto &instr : bb.get_instructions()) {
            if (!instr.is_void()) {
                context.offset_map[&instr] = reserve(instr.get_type());
            }
            // The naturally aligned object follows its pointer's eight-byte slot.
            if (instr.is_alloca()) {
                auto &alloca = static_cast<AllocaInst &>(instr);
                offset += alloca.get_alloca_type()->get_size();
            }
        }
    }
    context.frame_size = ALIGN(offset, PROLOGUE_ALIGN);
}

void CodeGen::copy_stmt() {
    for (auto &succ : context.bb->get_succ_basic_blocks()) {
        for (auto &inst : succ->get_instructions()) {
            if (inst.is_phi()) {
                // 遍历后继块中 phi 的定值 bb
                for (unsigned i = 1; i < inst.get_operands().size(); i += 2) {
                    // phi 的定值 bb 是当前翻译块
                    if (inst.get_operand(i) == context.bb) {
                        auto *lvalue = inst.get_operand(i - 1);
                        if (lvalue->get_type()->is_float_type()) {
                            load_to_freg(lvalue, FReg::fa(0));
                            store_from_freg(&inst, FReg::fa(0));
                        } else {
                            load_to_greg(lvalue, Reg::a(0));
                            store_from_greg(&inst, Reg::a(0));
                        }
                        break;
                    }
                    // 如果没有找到当前翻译块，说明是 undef，无事可做
                }
            } else {
                break;
            }
        }
    }
}

void CodeGen::load_to_greg(Value *val, const Reg &reg) {
    assert(val->get_type()->is_integer_type() ||
           val->get_type()->is_pointer_type());

    if (auto *constant = dynamic_cast<ConstantInt *>(val)) {
        int32_t val = constant->get_value();
        if (IS_IMM_12(val)) {
            append_inst(ADDI WORD, {reg.print(), "$zero", std::to_string(val)});
        } else {
            load_large_int32(val, reg);
        }
    } else if (auto *global = dynamic_cast<GlobalVariable *>(val)) {
        append_inst(LOAD_ADDR, {reg.print(), global->get_name()});
    } else {
        load_from_stack_to_greg(val, reg);
    }
}

void CodeGen::load_large_int32(int32_t val, const Reg &reg) {
    int32_t high_20 = val >> 12; // si20
    uint32_t low_12 = val & LOW_12_MASK;
    append_inst(LU12I_W, {reg.print(), std::to_string(high_20)});
    append_inst(ORI, {reg.print(), reg.print(), std::to_string(low_12)});
}

void CodeGen::load_large_int64(int64_t val, const Reg &reg) {
    append_inst("li.d", {reg.print(), std::to_string(val)});
}

void CodeGen::load_from_stack_to_greg(Value *val, const Reg &reg) {
    auto offset = context.offset_map.at(val);
    auto offset_str = std::to_string(offset);
    auto *type = val->get_type();
    if (IS_IMM_12(offset)) {
        if (type->is_int1_type()) {
            append_inst(LOAD BYTE, {reg.print(), "$fp", offset_str});
        } else if (type->is_int32_type()) {
            append_inst(LOAD WORD, {reg.print(), "$fp", offset_str});
        } else { // Pointer
            append_inst(LOAD DOUBLE, {reg.print(), "$fp", offset_str});
        }
    } else {
        load_large_int64(offset, reg);
        append_inst(ADD DOUBLE, {reg.print(), "$fp", reg.print()});
        if (type->is_int1_type()) {
            append_inst(LOAD BYTE, {reg.print(), reg.print(), "0"});
        } else if (type->is_int32_type()) {
            append_inst(LOAD WORD, {reg.print(), reg.print(), "0"});
        } else { // Pointer
            append_inst(LOAD DOUBLE, {reg.print(), reg.print(), "0"});
        }
    }
}

void CodeGen::store_from_greg(Value *val, const Reg &reg) {
    auto offset = context.offset_map.at(val);
    auto offset_str = std::to_string(offset);
    auto *type = val->get_type();
    if (IS_IMM_12(offset)) {
        if (type->is_int1_type()) {
            append_inst(STORE BYTE, {reg.print(), "$fp", offset_str});
        } else if (type->is_int32_type()) {
            append_inst(STORE WORD, {reg.print(), "$fp", offset_str});
        } else { // Pointer
            append_inst(STORE DOUBLE, {reg.print(), "$fp", offset_str});
        }
    } else {
        auto addr = Reg::t(8);
        load_large_int64(offset, addr);
        append_inst(ADD DOUBLE, {addr.print(), "$fp", addr.print()});
        if (type->is_int1_type()) {
            append_inst(STORE BYTE, {reg.print(), addr.print(), "0"});
        } else if (type->is_int32_type()) {
            append_inst(STORE WORD, {reg.print(), addr.print(), "0"});
        } else { // Pointer
            append_inst(STORE DOUBLE, {reg.print(), addr.print(), "0"});
        }
    }
}

void CodeGen::load_to_freg(Value *val, const FReg &freg) {
    assert(val->get_type()->is_float_type());
    if (auto *constant = dynamic_cast<ConstantFP *>(val)) {
        float val = constant->get_value();
        load_float_imm(val, freg);
    } else {
        auto offset = context.offset_map.at(val);
        auto offset_str = std::to_string(offset);
        if (IS_IMM_12(offset)) {
            append_inst(FLOAD SINGLE, {freg.print(), "$fp", offset_str});
        } else {
            auto addr = Reg::t(8);
            load_large_int64(offset, addr);
            append_inst(ADD DOUBLE, {addr.print(), "$fp", addr.print()});
            append_inst(FLOAD SINGLE, {freg.print(), addr.print(), "0"});
        }
    }
}

void CodeGen::load_float_imm(float val, const FReg &r) {
    int32_t bytes;
    static_assert(sizeof(bytes) == sizeof(val));
    std::memcpy(&bytes, &val, sizeof(bytes));
    load_large_int32(bytes, Reg::t(8));
    append_inst(GR2FR WORD, {r.print(), Reg::t(8).print()});
}

void CodeGen::store_from_freg(Value *val, const FReg &r) {
    auto offset = context.offset_map.at(val);
    if (IS_IMM_12(offset)) {
        auto offset_str = std::to_string(offset);
        append_inst(FSTORE SINGLE, {r.print(), "$fp", offset_str});
    } else {
        auto addr = Reg::t(8);
        load_large_int64(offset, addr);
        append_inst(ADD DOUBLE, {addr.print(), "$fp", addr.print()});
        append_inst(FSTORE SINGLE, {r.print(), addr.print(), "0"});
    }
}

void CodeGen::gen_prologue() {
    append_inst("move $t0, $sp");
    const auto adjustment = -static_cast<int64_t>(context.frame_size);
    if (adjustment >= IMM_12_MIN) {
        append_inst("addi.d", {"$sp", "$sp", std::to_string(adjustment)});
    } else {
        load_large_int64(context.frame_size, Reg::t(1));
        append_inst("sub.d $sp, $sp, $t1");
    }
    append_inst("st.d $ra, $t0, -8");
    append_inst("st.d $fp, $t0, -16");
    append_inst("move $fp, $t0");

    ArgRegisters args;
    for (auto &arg : context.func->get_args()) {
        const auto [in_freg, index] = args.next(arg.get_type());
        if (in_freg) {
            store_from_freg(&arg, FReg::fa(index));
        } else if (arg.get_type()->is_float_type()) {
            append_inst("movgr2fr.w", {"$ft0", Reg::a(index).print()});
            store_from_freg(&arg, FReg::ft(0));
        } else {
            store_from_greg(&arg, Reg::a(index));
        }
    }
}

void CodeGen::gen_epilogue() {
    append_inst(func_exit_label_name(context.func), ASMInstruction::Label);
    append_inst("ld.d $ra, $fp, -8");
    append_inst("ld.d $t0, $fp, -16");
    append_inst("move $sp, $fp");
    append_inst("move $fp, $t0");
    append_inst("jr $ra");
}

void CodeGen::gen_ret() {
    auto *ret = static_cast<ReturnInst *>(context.inst);
    if (ret->is_void_ret()) {
        // The evaluation harness expects void main to return zero.
        if (context.func->get_name() == "main")
            append_inst("move $a0, $zero");
    } else {
        auto *value = ret->get_operand(0);
        if (value->get_type()->is_float_type())
            load_to_freg(value, FReg::fa(0));
        else
            load_to_greg(value, Reg::a(0));
    }
    append_inst("b", {func_exit_label_name(context.func)});
}

void CodeGen::gen_br() {
    auto *branch = static_cast<BranchInst *>(context.inst);
    if (branch->is_cond_br()) {
        load_to_greg(branch->get_condition(), Reg::t(0));
        auto *if_true = static_cast<BasicBlock *>(branch->get_operand(1));
        auto *if_false = static_cast<BasicBlock *>(branch->get_operand(2));
        append_inst("bnez", {"$t0", label_name(if_true)});
        append_inst("b", {label_name(if_false)});
    } else {
        auto *target = static_cast<BasicBlock *>(branch->get_operand(0));
        append_inst("b", {label_name(target)});
    }
}

void CodeGen::gen_binary() {
    load_to_greg(context.inst->get_operand(0), Reg::t(0));
    load_to_greg(context.inst->get_operand(1), Reg::t(1));
    switch (context.inst->get_instr_type()) {
    case Instruction::add:
        output.emplace_back("add.w $t2, $t0, $t1");
        break;
    case Instruction::sub:
        output.emplace_back("sub.w $t2, $t0, $t1");
        break;
    case Instruction::mul:
        output.emplace_back("mul.w $t2, $t0, $t1");
        break;
    case Instruction::sdiv:
        output.emplace_back("div.w $t2, $t0, $t1");
        break;
    default:
        assert(false);
    }
    store_from_greg(context.inst, Reg::t(2));
}

void CodeGen::gen_float_binary() {
    load_to_freg(context.inst->get_operand(0), FReg::ft(0));
    load_to_freg(context.inst->get_operand(1), FReg::ft(1));
    const char *op;
    switch (context.inst->get_instr_type()) {
    case Instruction::fadd:
        op = FADD SINGLE;
        break;
    case Instruction::fsub:
        op = FSUB SINGLE;
        break;
    case Instruction::fmul:
        op = FMUL SINGLE;
        break;
    case Instruction::fdiv:
        op = FDIV SINGLE;
        break;
    default:
        throw unreachable_error{__FUNCTION__};
    }
    append_inst(op, {"$ft2", "$ft0", "$ft1"});
    store_from_freg(context.inst, FReg::ft(2));
}

void CodeGen::gen_alloca() {
    auto *inst = static_cast<AllocaInst *>(context.inst);
    auto offset = context.offset_map.at(inst) -
                  static_cast<int>(inst->get_alloca_type()->get_size());
    if (IS_IMM_12(offset)) {
        append_inst("addi.d", {"$t0", "$fp", std::to_string(offset)});
    } else {
        load_large_int64(offset, Reg::t(0));
        append_inst("add.d $t0, $fp, $t0");
    }
    store_from_greg(inst, Reg::t(0));
}

void CodeGen::gen_load() {
    auto *type = context.inst->get_type();
    load_to_greg(context.inst->get_operand(0), Reg::t(0));
    if (type->is_float_type()) {
        append_inst("fld.s $ft0, $t0, 0");
        store_from_freg(context.inst, FReg::ft(0));
    } else {
        const auto op = std::string(LOAD) + integer_width(type);
        append_inst(op.c_str(), {"$t1", "$t0", "0"});
        store_from_greg(context.inst, Reg::t(1));
    }
}

void CodeGen::gen_store() {
    auto *store = static_cast<StoreInst *>(context.inst);
    auto *value = store->get_rval();
    load_to_greg(store->get_lval(), Reg::t(0));
    if (value->get_type()->is_float_type()) {
        load_to_freg(value, FReg::ft(0));
        append_inst("fst.s $ft0, $t0, 0");
    } else {
        load_to_greg(value, Reg::t(1));
        const auto op = std::string(STORE) + integer_width(value->get_type());
        append_inst(op.c_str(), {"$t1", "$t0", "0"});
    }
}

void CodeGen::gen_icmp() {
    load_to_greg(context.inst->get_operand(0), Reg::t(0));
    load_to_greg(context.inst->get_operand(1), Reg::t(1));
    switch (context.inst->get_instr_type()) {
    case Instruction::ge:
        append_inst("slt $t2, $t0, $t1");
        append_inst("xori $t2, $t2, 1");
        break;
    case Instruction::gt:
        append_inst("slt $t2, $t1, $t0");
        break;
    case Instruction::le:
        append_inst("slt $t2, $t1, $t0");
        append_inst("xori $t2, $t2, 1");
        break;
    case Instruction::lt:
        append_inst("slt $t2, $t0, $t1");
        break;
    case Instruction::eq:
        append_inst("xor $t2, $t0, $t1");
        append_inst("sltui $t2, $t2, 1");
        break;
    case Instruction::ne:
        append_inst("xor $t2, $t0, $t1");
        append_inst("sltu $t2, $zero, $t2");
        break;
    default:
        throw unreachable_error{__FUNCTION__};
    }
    store_from_greg(context.inst, Reg::t(2));
}

void CodeGen::gen_fcmp() {
    load_to_freg(context.inst->get_operand(0), FReg::ft(0));
    load_to_freg(context.inst->get_operand(1), FReg::ft(1));
    // Light IR emits unordered predicates (including ueq and une).
    switch (context.inst->get_instr_type()) {
    case Instruction::fge:
        append_inst("fcmp.cule.s $fcc0, $ft1, $ft0");
        break;
    case Instruction::fgt:
        append_inst("fcmp.cult.s $fcc0, $ft1, $ft0");
        break;
    case Instruction::fle:
        append_inst("fcmp.cule.s $fcc0, $ft0, $ft1");
        break;
    case Instruction::flt:
        append_inst("fcmp.cult.s $fcc0, $ft0, $ft1");
        break;
    case Instruction::feq:
        append_inst("fcmp.cueq.s $fcc0, $ft0, $ft1");
        break;
    case Instruction::fne:
        append_inst("fcmp.ceq.s $fcc0, $ft0, $ft1");
        break;
    default:
        throw unreachable_error{__FUNCTION__};
    }
    append_inst("movcf2gr $t0, $fcc0");
    if (context.inst->get_instr_type() == Instruction::fne)
        append_inst("xori $t0, $t0, 1");
    store_from_greg(context.inst, Reg::t(0));
}

void CodeGen::gen_zext() {
    auto *source = context.inst->get_operand(0);
    assert(source->get_type()->is_int1_type());
    load_to_greg(source, Reg::t(0));
    append_inst("andi $t0, $t0, 1");
    store_from_greg(context.inst, Reg::t(0));
}

void CodeGen::gen_call() {
    auto *callee = static_cast<Function *>(context.inst->get_operand(0));
    ArgRegisters args;
    for (unsigned i = 1; i < context.inst->get_num_operand(); ++i) {
        auto *arg = context.inst->get_operand(i);
        const auto [in_freg, index] = args.next(arg->get_type());
        if (in_freg) {
            load_to_freg(arg, FReg::fa(index));
        } else if (arg->get_type()->is_float_type()) {
            load_to_freg(arg, FReg::ft(0));
            append_inst("movfr2gr.s", {Reg::a(index).print(), "$ft0"});
        } else {
            load_to_greg(arg, Reg::a(index));
        }
    }
    append_inst("bl", {callee->get_name()});
    if (context.inst->get_type()->is_float_type())
        store_from_freg(context.inst, FReg::fa(0));
    else if (!context.inst->is_void())
        store_from_greg(context.inst, Reg::a(0));
}

/*
 * %op = getelementptr [10 x i32], [10 x i32]* %op, i32 0, i32 %op
 * %op = getelementptr        i32,        i32* %op, i32 %op
 *
 * Memory layout
 *       -            ^
 * +-----------+      | Smaller address
 * |  arg ptr  |---+  |
 * +-----------+   |  |
 * |           |   |  |
 * +-----------+   /  |
 * |           |<--   |
 * |           |   \  |
 * |           |   |  |
 * |   Array   |   |  |
 * |           |   |  |
 * |           |   |  |
 * |           |   |  |
 * +-----------+   |  |
 * |  Pointer  |---+  |
 * +-----------+      |
 * |           |      |
 * +-----------+      |
 * |           |      |
 * +-----------+      |
 * |           |      |
 * +-----------+      | Larger address
 *       +
 */
void CodeGen::gen_gep() {
    auto *base = context.inst->get_operand(0);
    auto *element = base->get_type()->get_pointer_element_type();
    load_to_greg(base, Reg::t(0));
    for (unsigned i = 1; i < context.inst->get_num_operand(); ++i) {
        // The first index strides over complete pointees, then descend arrays.
        if (i > 1)
            element = element->get_array_element_type();
        auto *index = context.inst->get_operand(i);
        auto *constant = dynamic_cast<ConstantInt *>(index);
        if (constant && constant->get_value() == 0)
            continue;
        const auto stride = element->get_size();
        load_to_greg(index, Reg::t(1));
        // GEP indices are sign-extended to the pointer width.
        if (index->get_type()->is_int1_type())
            append_inst("sub.d $t1, $zero, $t1");
        if (stride != 1) {
            load_large_int64(stride, Reg::t(2));
            append_inst("mul.d $t1, $t1, $t2");
        }
        append_inst("add.d $t0, $t0, $t1");
    }
    store_from_greg(context.inst, Reg::t(0));
}

void CodeGen::gen_sitofp() {
    load_to_greg(context.inst->get_operand(0), Reg::t(0));
    if (context.inst->get_operand(0)->get_type()->is_int1_type())
        append_inst("sub.w $t0, $zero, $t0");
    append_inst("movgr2fr.w $ft0, $t0");
    append_inst("ffint.s.w $ft0, $ft0");
    store_from_freg(context.inst, FReg::ft(0));
}

void CodeGen::gen_fptosi() {
    load_to_freg(context.inst->get_operand(0), FReg::ft(0));
    append_inst("ftintrz.w.s $ft0, $ft0");
    append_inst("movfr2gr.s $t0, $ft0");
    store_from_greg(context.inst, Reg::t(0));
}

void CodeGen::run() {
    // 确保每个函数中基本块的名字都被设置好
    m->set_print_name();

    /* 使用 GNU 伪指令为全局变量分配空间
     * 你可以使用 `la.local` 指令将标签 (全局变量) 的地址载入寄存器中, 比如
     * 要将 `a` 的地址载入 $t0, 只需要 `la.local $t0, a`
     */
    if (!m->get_global_variable().empty()) {
        append_inst("Global variables", ASMInstruction::Comment);
        /* 虽然下面两条伪指令可以简化为一条 `.bss` 伪指令, 但是我们还是选择使用
         * `.section` 将全局变量放到可执行文件的 BSS 段, 原因如下:
         * - 尽可能对齐交叉编译器 loongarch64-unknown-linux-gnu-gcc 的行为
         * - 支持更旧版本的 GNU 汇编器, 因为 `.bss` 伪指令是应该相对较新的指令,
         *   GNU 汇编器在 2023 年 2 月的 2.37 版本才将其引入
         */
        append_inst(".text", ASMInstruction::Atrribute);
        append_inst(".section", {".bss", "\"aw\"", "@nobits"},
                    ASMInstruction::Atrribute);
        for (auto &global : m->get_global_variable()) {
            auto *type = global.get_type()->get_pointer_element_type();
            auto size = type->get_size();
            append_inst(".balign", {std::to_string(type_alignment(type))},
                        ASMInstruction::Atrribute);
            append_inst(".globl", {global.get_name()},
                        ASMInstruction::Atrribute);
            append_inst(".type", {global.get_name(), "@object"},
                        ASMInstruction::Atrribute);
            append_inst(".size", {global.get_name(), std::to_string(size)},
                        ASMInstruction::Atrribute);
            append_inst(global.get_name(), ASMInstruction::Label);
            append_inst(".space", {std::to_string(size)},
                        ASMInstruction::Atrribute);
        }
    }

    // 函数代码段
    output.emplace_back(".text", ASMInstruction::Atrribute);
    for (auto &func : m->get_functions()) {
        if (not func.is_declaration()) {
            // 更新 context
            context.clear();
            context.func = &func;

            // 函数信息
            append_inst(".globl", {func.get_name()}, ASMInstruction::Atrribute);
            append_inst(".type", {func.get_name(), "@function"},
                        ASMInstruction::Atrribute);
            append_inst(func.get_name(), ASMInstruction::Label);

            // 分配函数栈帧
            allocate();
            // 生成 prologue
            gen_prologue();

            for (auto &bb : func.get_basic_blocks()) {
                context.bb = &bb;
                append_inst(label_name(context.bb), ASMInstruction::Label);
                for (auto &instr : bb.get_instructions()) {
                    // For debug
                    append_inst(instr.print(), ASMInstruction::Comment);
                    context.inst = &instr; // 更新 context
                    switch (instr.get_instr_type()) {
                    case Instruction::ret:
                        gen_ret();
                        break;
                    case Instruction::br:
                        copy_stmt();
                        gen_br();
                        break;
                    case Instruction::add:
                    case Instruction::sub:
                    case Instruction::mul:
                    case Instruction::sdiv:
                        gen_binary();
                        break;
                    case Instruction::fadd:
                    case Instruction::fsub:
                    case Instruction::fmul:
                    case Instruction::fdiv:
                        gen_float_binary();
                        break;
                    case Instruction::alloca:
                        /* 对于 alloca 指令，我们已经为 alloca
                         * 的内容分配空间，在此我们还需保存 alloca
                         * 指令自身产生的定值，即指向 alloca 空间起始地址的指针
                         */
                        gen_alloca();
                        break;
                    case Instruction::load:
                        gen_load();
                        break;
                    case Instruction::store:
                        gen_store();
                        break;
                    case Instruction::ge:
                    case Instruction::gt:
                    case Instruction::le:
                    case Instruction::lt:
                    case Instruction::eq:
                    case Instruction::ne:
                        gen_icmp();
                        break;
                    case Instruction::fge:
                    case Instruction::fgt:
                    case Instruction::fle:
                    case Instruction::flt:
                    case Instruction::feq:
                    case Instruction::fne:
                        gen_fcmp();
                        break;
                    case Instruction::phi:
                        /* for phi, just convert to a series of
                         * copy-stmts */
                        /* we can collect all phi and deal them at
                         * the end */
                        break;
                    case Instruction::call:
                        gen_call();
                        break;
                    case Instruction::getelementptr:
                        gen_gep();
                        break;
                    case Instruction::zext:
                        gen_zext();
                        break;
                    case Instruction::fptosi:
                        gen_fptosi();
                        break;
                    case Instruction::sitofp:
                        gen_sitofp();
                        break;
                    }
                }
            }
            // 生成 epilogue
            gen_epilogue();
        }
    }
}

std::string CodeGen::print() const {
    std::string result;
    for (const auto &inst : output) {
        result += inst.format();
    }
    return result;
}
