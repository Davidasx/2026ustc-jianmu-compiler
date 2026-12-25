#include "LICM.hpp"

#include <algorithm>
#include <unordered_set>
#include "Constant.hpp"
#include <vector>

#include "BasicBlock.hpp"
#include "Function.hpp"
#include "Instruction.hpp"
#include "PassManager.hpp"

/**
 * @brief 循环不变式外提Pass的主入口函数
 * 
 */
void LoopInvariantCodeMotion::run()
{
    func_info_ = new FuncInfo(m_);
    func_info_->run();
    for (auto func : m_->get_functions())
    {
        if (func->is_declaration()) continue;
        loop_detection_ = new LoopDetection(func);
        loop_detection_->run();
        for (auto loop : loop_detection_->get_loops())
        {
            // 遍历处理顶层循环
            if (loop->get_parent() == nullptr) traverse_loop(loop);
        }
        delete loop_detection_;
        loop_detection_ = nullptr;
    }
    delete func_info_;
    func_info_ = nullptr;
}

/**
 * @brief 遍历循环及其子循环
 * @param loop 当前要处理的循环
 * 
 */
void LoopInvariantCodeMotion::traverse_loop(Loop* loop)
{
    // 先外层再内层，这样不用在插入 preheader 后更改循环
    run_on_loop(loop);
    for (auto sub_loop : loop->get_sub_loops())
    {
        traverse_loop(sub_loop);
    }
}

std::unordered_set<Value*> LoopInvariantCodeMotion::collect_loop_store_vars(Loop *loop)
{
    std::unordered_set<Value *> written;
    for (auto bb : loop->get_blocks()) {
        for (auto inst : bb->get_instructions()) {
            if (auto store = dynamic_cast<StoreInst *>(inst)) {
                written.insert(FuncInfo::store_ptr(store));
            } else if (auto call = dynamic_cast<CallInst *>(inst)) {
                auto indirect = func_info_->get_stores(call);
                written.insert(indirect.begin(), indirect.end());
            }
        }
    }
    return written;
}

std::vector<Instruction*> LoopInvariantCodeMotion::collect_insts(Loop *loop)
{
    std::vector<Instruction *> result;
    for (auto bb : loop->get_blocks()) {
        auto &insts = bb->get_instructions();
        result.insert(result.end(), insts.begin(), insts.end());
    }
    return result;
}

namespace {
// 两个形参可能指向同一数组，形参也可能指向全局数组。
bool may_change(Value *base, const std::unordered_set<Value *> &written) {
    if (written.count(base)) return true;
    auto external_array = [](Value *v) {
        return v->is<Argument>() || (v->is<GlobalVariable>() &&
               v->get_type()->get_pointer_element_type()->is_array_type());
    };
    if (!external_array(base)) return false;
    for (auto other : written) {
        if (external_array(other) && (base->is<Argument>() || other->is<Argument>()))
            return true;
    }
    return false;
}

// 仅提前读取已知对象范围内的地址。数组实参是 gep(array, 0, 0)，
// 形参访问是 gep(arg, i)，在调用点用实际数组的长度检查 i。
bool safe_address(Value *ptr, CallInst *site = nullptr) {
    if (ptr->is<GlobalVariable>() || ptr->is<AllocaInst>()) return true;
    auto gep = dynamic_cast<GetElementPtrInst *>(ptr);
    if (!gep) return false;
    auto index = dynamic_cast<ConstantInt *>(gep->get_operand(gep->get_num_operand() - 1));
    if (!index || index->get_value() < 0) return false;
    auto base = gep->get_operand(0);
    if (auto arg = dynamic_cast<Argument *>(base)) {
        if (!site || gep->get_num_operand() != 2) return false;
        gep = dynamic_cast<GetElementPtrInst *>(site->get_operand(arg->get_arg_no() + 1));
        if (!gep || gep->get_num_operand() != 3) return false;
        auto offset = dynamic_cast<ConstantInt *>(gep->get_operand(2));
        if (!offset || offset->get_value() != 0) return false;
        base = gep->get_operand(0);
    }
    if (gep->get_num_operand() != 3 || !(base->is<GlobalVariable>() || base->is<AllocaInst>()))
        return false;
    auto first = dynamic_cast<ConstantInt *>(gep->get_operand(1));
    auto array = dynamic_cast<ArrayType *>(base->get_type()->get_pointer_element_type());
    return first && first->get_value() == 0 && array &&
           static_cast<unsigned>(index->get_value()) < array->get_num_of_elements();
}

bool safe_calculation(Instruction *inst) {
    if (inst->is_div()) {
        auto d = dynamic_cast<ConstantInt *>(inst->get_operand(1));
        // 同时排除 INT_MIN / -1。
        return d && d->get_value() != 0 && d->get_value() != -1;
    }
    if (inst->is_fdiv()) {
        auto d = dynamic_cast<ConstantFP *>(inst->get_operand(1));
        return d && d->get_value() != 0.0f;
    }
    return inst->isBinary() || inst->is_cmp() || inst->is_fcmp() || inst->is_gep() ||
           inst->is_zext() || inst->is_si2fp() || inst->is_fp2si();
}

// 纯函数也可能递归、死循环或触发异常。只推测执行逐条验证过的直线函数。
bool safe_call(CallInst *call, FuncInfo *info, const std::unordered_set<Value *> &written) {
    auto func = call->get_operand(0)->as<Function>();
    if (info->use_io(func) || !info->get_stores(call).empty()) return false;
    for (auto base : info->get_loads(call))
        if (may_change(base, written)) return false;
    if (func->get_basic_blocks().size() != 1) return false;
    for (auto inst : func->get_entry_block()->get_instructions()) {
        if (inst->is_ret() || safe_calculation(inst)) continue;
        if (inst->is_load() && safe_address(inst->get_operand(0), call)) continue;
        return false;
    }
    return true;
}

BasicBlock *get_preheader(Loop *loop) {
    auto header = loop->get_header();
    const auto &blocks = loop->get_blocks();
    std::unordered_set<BasicBlock *> inside(blocks.begin(), blocks.end());
    std::vector<BasicBlock *> outside;
    for (auto pred : header->get_pre_basic_blocks())
        if (!inside.count(pred)) outside.push_back(pred);
    if (outside.empty()) return nullptr;
    if (outside.size() == 1 && outside.front()->get_succ_basic_blocks().size() == 1)
        return outside.front();

    auto pre = BasicBlock::create(header->get_module(), "", header->get_parent());
    for (auto inst : header->get_instructions()) {
        if (!inst->is_phi()) continue;
        auto phi = inst->as<PhiInst>();
        auto pairs = phi->get_phi_pairs();
        phi->remove_all_operands();
        auto merge = outside.size() > 1 ? PhiInst::create_phi(phi->get_type(), pre) : nullptr;
        for (auto [value, pred] : pairs) {
            if (inside.count(pred)) phi->add_phi_pair_operand(value, pred);
            else if (merge) merge->add_phi_pair_operand(value, pred);
            else phi->add_phi_pair_operand(value, pre);
        }
        if (merge) phi->add_phi_pair_operand(merge, pre);
    }
    // replace_all_bb_match 同步修改跳转操作数和 CFG 两端的邻接表。
    for (auto pred : outside)
        pred->get_terminator()->as<BranchInst>()->replace_all_bb_match(header, pre);
    BranchInst::create_br(header, pre);
    for (auto parent = loop->get_parent(); parent; parent = parent->get_parent())
        parent->add_block(pre);
    return pre;
}
} // namespace

void LoopInvariantCodeMotion::run_on_loop(Loop *loop)
{
    auto written = collect_loop_store_vars(loop);
    auto instructions = collect_insts(loop);
    std::unordered_set<Value *> remaining(instructions.begin(), instructions.end());
    std::vector<Instruction *> candidates;
    for (auto inst : instructions) {
        bool safe = safe_calculation(inst);
        if (auto load = dynamic_cast<LoadInst *>(inst))
            safe = !may_change(FuncInfo::load_ptr(load), written) && safe_address(load->get_ptr());
        if (auto call = dynamic_cast<CallInst *>(inst))
            safe = safe_call(call, func_info_, written);
        if (safe) candidates.push_back(inst);
    }

    // remaining 中保留所有不能移动或尚未证明不变的定义。
    std::vector<Instruction *> ordered;
    bool changed;
    do {
        changed = false;
        for (auto inst : candidates) {
            if (!remaining.count(inst)) continue;
            const auto &ops = inst->get_operands();
            if (std::any_of(ops.begin(), ops.end(), [&](Value *v) { return remaining.count(v); }))
                continue;
            remaining.erase(inst);
            ordered.push_back(inst);
            changed = true;
        }
    } while (changed);
    if (ordered.empty()) return;
    auto pre = get_preheader(loop);
    if (!pre) return;
    loop->set_preheader(pre);
    for (auto inst : ordered) {
        inst->get_parent()->remove_instr(inst);
        inst->set_parent(pre);
        pre->add_instr_before_terminator(inst);
    }
}
