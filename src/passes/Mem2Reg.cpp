#include "Mem2Reg.hpp"

#include "IRBuilder.hpp"
#include "Value.hpp"


// ptr 是否是非数组 alloca 变量(是则转换为 AllocaInst)
static AllocaInst* is_not_array_alloca(Value* ptr)
{
    auto alloca = dynamic_cast<AllocaInst*>(ptr);
    if (alloca != nullptr && !alloca->get_alloca_type()->is_array_type()) return alloca;
    return nullptr;
}

/**
 * @brief Mem2Reg Pass的主入口函数
 *
 * 该函数执行内存到寄存器的提升过程，将栈上的局部变量提升到SSA格式。
 * 主要步骤：
 * 1. 创建并运行支配树分析
 * 2. 对每个非声明函数：
 *    - 清空相关数据结构
 *    - 插入必要的phi指令
 *    - 执行变量重命名
 *
 * 注意：函数执行后，冗余的局部变量分配指令将由后续的死代码删除Pass处理
 */
void Mem2Reg::run() {
    // 以函数为单元遍历实现 Mem2Reg 算法
    for (auto f : m_->get_functions()) {
        if (f->is_declaration())
            continue;
        func_ = f;
        // 创建 func_ 支配树
        dominators_ = new Dominators(func_);
        // 建立支配树
        dominators_->run();
        allocas_.clear();
        var_val_stack.clear();
        phi_to_alloca_.clear();
        bb_to_phi_.clear();
        if (!func_->get_basic_blocks().empty()) {
            // 对应伪代码中 phi 指令插入的阶段
            generate_phi();
            // 确保每个局部变量的栈都有初始值
            for (auto var : allocas_)
                var_val_stack[var].emplace_back(var->get_alloca_type()->is_float_type() ? static_cast<Value*>(ConstantFP::get(0, m_)) : static_cast<Value*>(ConstantInt::get(0, m_)));
            // 对应伪代码中重命名阶段
            rename(func_->get_entry_block());
        }
        delete dominators_;
        dominators_ = nullptr;
        // 后续 DeadCode 将移除冗余的局部变量的分配空间
    }
}

/**
 * @brief 在必要的位置插入phi指令
 *
 * 该函数实现了经典的phi节点插入算法：
 * 1. 收集全局活跃变量：
 *    - 扫描所有store指令
 *    - 识别在多个基本块中被赋值的变量
 *
 * 2. 插入phi指令：
 *    - 对每个全局活跃变量
 *    - 在其定值点的支配边界处插入phi指令
 *    - 使用工作表法处理迭代式的phi插入
 *
 * phi指令的插入遵循最小化原则，只在必要的位置插入phi节点
 */
void Mem2Reg::generate_phi() {
    // 步骤一：找到活跃在多个 block 的名字集合，以及它们所属的 bb 块

    // global_live_var_name 包括函数中所有非数组 alloca 变量
    std::set<AllocaInst *> not_array_allocas;
    // 每个 alloca 在什么基本块被 store (可能重复)
    std::map<AllocaInst*, std::list<BasicBlock *>> allocas_stored_bbs;
    for (auto bb : func_->get_basic_blocks()) {
        for (auto instr : bb->get_instructions()) {
            if (instr->is_store()) {
                // store i32 a, i32 *b
                // a is r_val, b is l_val
                auto l_val = dynamic_cast<StoreInst*>(instr)->get_ptr();
                if (auto lalloca = is_not_array_alloca(l_val)) {
                    if (!not_array_allocas.count(lalloca))
                    {
                        not_array_allocas.insert(lalloca);
                        allocas_.emplace_back(lalloca);
                    }
                    allocas_stored_bbs[lalloca].emplace_back(bb);
                }
            }
        }
    }

    // 步骤二：从支配树获取支配边界信息，并在对应位置插入 phi 指令

    // 基本块是否已经有了对特定 alloca 变量的 phi
    std::set<std::pair<BasicBlock *, AllocaInst *>> bb_has_var_phi;
    for (auto var : not_array_allocas) {
        std::vector<BasicBlock *> work_list;
        std::set<BasicBlock*> already_handled;
        work_list.assign(allocas_stored_bbs[var].begin(), allocas_stored_bbs[var].end());
        for (unsigned i = 0; i < work_list.size(); i++) {
            auto bb = work_list[i];
            // 防止在同一基本块重复运行
            if (already_handled.count(bb)) continue;
            already_handled.emplace(bb);
            for (auto bb_dominance_frontier_bb :
                dominators_->get_dominance_frontier(bb)) {
                if (bb_has_var_phi.find({bb_dominance_frontier_bb, var}) ==
                    bb_has_var_phi.end()) {
                    // generate phi for bb_dominance_frontier_bb & add
                    // bb_dominance_frontier_bb to work list
                    auto phi = PhiInst::create_phi(
                        var->get_type()->get_pointer_element_type(),
                        bb_dominance_frontier_bb);
                    phi_to_alloca_.emplace(phi, var);
                    bb_to_phi_[bb_dominance_frontier_bb].emplace_back(phi);
                    work_list.push_back(bb_dominance_frontier_bb);
                    bb_has_var_phi.emplace(bb_dominance_frontier_bb, var);
                }
            }
        }
    }
}

void Mem2Reg::rename(BasicBlock *bb) {
    std::vector<AllocaInst *> pushed;
    std::set<Instruction *> obsolete;
    auto define = [&](AllocaInst *var, Value *value) {
        var_val_stack.at(var).push_back(value);
        pushed.push_back(var);
    };

    for (auto phi : bb_to_phi_[bb])
        define(phi_to_alloca_.at(phi), phi);

    for (auto inst : bb->get_instructions()) {
        if (auto store = dynamic_cast<StoreInst *>(inst)) {
            auto var = is_not_array_alloca(store->get_ptr());
            if (!var_val_stack.count(var)) continue;
            define(var, store->get_val());
            obsolete.insert(store);
        } else if (auto load = dynamic_cast<LoadInst *>(inst)) {
            auto var = is_not_array_alloca(load->get_ptr());
            if (!var_val_stack.count(var)) continue;
            load->replace_all_use_with(var_val_stack.at(var).back());
            obsolete.insert(load);
        }
    }

    // phi 的输入对应 CFG 边，递归和作用域恢复则按支配树进行。
    for (auto succ : bb->get_succ_basic_blocks()) {
        for (auto phi : bb_to_phi_[succ]) {
            auto var = phi_to_alloca_.at(phi);
            phi->add_phi_pair_operand(var_val_stack.at(var).back(), bb);
        }
    }
    for (auto child : dominators_->get_dom_tree_succ_blocks(bb))
        rename(child);
    for (auto var : pushed) var_val_stack.at(var).pop_back();
    bb->erase_instrs(obsolete);
}

