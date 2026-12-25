// Exercise entry edges that the structured Cminusf frontend normally splits.
#include "IRBuilder.hpp"
#include "LICM.hpp"

#include <cassert>
#include <iostream>
#include <map>

static void check_preheader(Module &m, bool multiple) {
    auto i32 = m.get_int32_type();
    auto f = Function::create(FunctionType::get(i32, {i32}), "test", &m);
    auto block = [&] { return BasicBlock::create(&m, "", f); };
    auto entry = block();
    auto alt = multiple ? block() : nullptr;
    auto header = block();
    auto body = block();
    auto exit = block();
    auto arg = f->get_args().front();
    auto zero = ConstantInt::get(0, &m);
    auto one = ConstantInt::get(1, &m);
    IRBuilder ir(entry, &m);
    ir.create_cond_br(ir.create_icmp_gt(arg, zero), header, multiple ? alt : exit);
    if (alt) {
        ir.set_insert_point(alt);
        ir.create_br(header);
    }
    ir.set_insert_point(header);
    auto phi = PhiInst::create_phi(i32, header);
    phi->add_phi_pair_operand(zero, entry);
    if (alt) phi->add_phi_pair_operand(one, alt);
    ir.create_cond_br(ir.create_icmp_lt(phi, arg), body, exit);
    ir.set_insert_point(body);
    auto factor = ir.create_imul(arg, arg);
    auto step = ir.create_iadd(factor, one);
    auto next = ir.create_iadd(phi, step);
    phi->add_phi_pair_operand(next, body);
    ir.create_br(header);
    ir.set_insert_point(exit);
    ir.create_ret(zero);

    Dominators dom(f);
    dom.run();
    assert(dom.get_idom(header) == entry && dom.get_idom(body) == header);
    assert(dom.get_dominance_frontier(body).count(header));
    LoopInvariantCodeMotion(&m).run();
    f->check_for_block_relation_error();
    auto pre = step->get_parent();
    assert(pre != entry && pre != alt && pre != body && pre != header);
    assert(pre->get_succ_basic_blocks() == std::list<BasicBlock *>{header});
    assert(pre->get_pre_basic_blocks().size() == (multiple ? 2u : 1u));
    assert(factor->get_parent() == pre && next->get_parent() == body);
    auto it = pre->get_instructions().rbegin();
    assert((*it++)->is_br() && *it++ == step && *it++ == factor);
    std::map<BasicBlock *, Value *> inputs;
    for (auto [val, pred] : phi->get_phi_pairs()) inputs[pred] = val;
    assert(phi->get_num_operand() == 4 && inputs[body] == next);
    if (multiple) {
        auto merged = inputs.at(pre)->as<PhiInst>();
        assert(merged->get_parent() == pre && merged->get_num_operand() == 4);
        inputs.clear();
        for (auto [val, pred] : merged->get_phi_pairs()) inputs[pred] = val;
        assert(inputs[entry] == zero && inputs[alt] == one);
    } else {
        assert(inputs[pre] == zero);
    }
    dom.run();
    assert(dom.get_idom(header) == pre);
}

int main() {
    // Light IR caches constants by Module address. Keep both addresses live.
    Module single, multiple;
    check_preheader(single, false);
    check_preheader(multiple, true);
    std::cout << "2/2 preheader checks passed\n";
}
