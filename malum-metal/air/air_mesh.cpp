/* air_mesh.cpp - see air_mesh.h. Works on AIR, so that the translator, the pipeline cache and the draws see an ordinary vertex function. */
#include "air_mesh.h"

#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Bitcode/BitcodeReader.h"
#include "llvm/Bitcode/BitcodeWriter.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Linker/Linker.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Transforms/Utils/Cloning.h"

#include <cstdlib>
#include <cstring>
#include <string>

using namespace llvm;

namespace {

enum { AS_CONSTANT = 2, AS_THREADGROUP = 3, AS_PAYLOAD = 6 };
enum { MAX_MESH_VERTICES = 256, MAX_MESH_PRIMITIVES = 1024, MAX_PAYLOAD = 16384 }; /* Metal's limits */

StringRef text(const Metadata *m) {
    const auto *s = dyn_cast_or_null<MDString>(m);
    return s ? s->getString() : StringRef();
}
bool integer(const Metadata *m, uint64_t &value) {
    const auto *c = mdconst::dyn_extract_or_null<ConstantInt>(m);
    if (c) value = c->getZExtValue();
    return c;
}
int key_at(const MDNode *n, StringRef key) {
    for (unsigned i = 0; i < n->getNumOperands(); ++i)
        if (text(n->getOperand(i)) == key) return (int)i;
    return -1;
}
bool number_after(const MDNode *n, StringRef key, uint64_t &value) {
    const int at = key_at(n, key);
    return at >= 0 && (unsigned)at + 1 < n->getNumOperands() && integer(n->getOperand(at + 1), value);
}

/* One of the two functions in the joined module. */
struct Stage {
    Function *fn = nullptr;
    const MDNode *node = nullptr; /* its entry of !air.object or !air.mesh */
    const MDNode *args() const { return cast<MDNode>(node->getOperand(2)); }
};

/* What the mesh function writes for a vertex or a primitive: an array in private memory, and a member of the vertex function's result. */
struct Output {
    AllocaInst *memory;
    bool primitive;
};

struct Converter {
    LLVMContext context;
    std::unique_ptr<Module> module;
    Stage object, mesh;
    struct mf_air_mesh *out;
    std::string why;

    Function *entry = nullptr;
    SmallVector<Metadata *, 32> arguments; /* !air.vertex's */
    uint64_t max_vertices = 0, max_primitives = 0;
    unsigned corners = 0; /* of a primitive */
    uint32_t grids = 1;
    Value *grid = nullptr, *group = nullptr, *mesh_grid = nullptr, *mesh_group = nullptr;

    Type *i32() { return Type::getInt32Ty(context); }
    Type *uint3() { return FixedVectorType::get(i32(), 3); }
    bool fail(const Twine &reason) {
        if (why.empty()) why = reason.str();
        return false;
    }

    std::unique_ptr<Module> parse(const struct mf_air_mesh_function *f, StringRef kind, StringRef name) {
        auto buffer = MemoryBuffer::getMemBuffer(StringRef((const char *)f->bitcode, f->size), "air", false);
        Expected<std::unique_ptr<Module>> parsed = parseBitcodeFile(buffer->getMemBufferRef(), context);
        if (!parsed) {
            fail(kind + " function: " + toString(parsed.takeError()));
            return nullptr;
        }
        Function *fn = (*parsed)->getFunction(f->name);
        if (!fn || fn->isDeclaration()) {
            fail(kind + " function " + f->name + " is not in its module");
            return nullptr;
        }
        /* both modules may have helpers and constants of the same name */
        for (GlobalObject &g : (*parsed)->global_objects())
            if (!g.isDeclaration() && !g.hasAppendingLinkage()) g.setLinkage(GlobalValue::InternalLinkage);
        fn->setLinkage(GlobalValue::ExternalLinkage);
        fn->setName(name);
        return std::move(*parsed);
    }

    bool locate(Stage &s, StringRef metadata, StringRef name) {
        s.fn = module->getFunction(name);
        const NamedMDNode *all = module->getNamedMetadata(metadata);
        for (unsigned i = 0; all && i < all->getNumOperands(); ++i) {
            const MDNode *const n = all->getOperand(i);
            const auto *f = n->getNumOperands() >= 3 ? dyn_cast_or_null<ValueAsMetadata>(n->getOperand(0)) : nullptr;
            if (f && f->getValue() == s.fn && isa_and_nonnull<MDNode>(n->getOperand(2).get())) s.node = n;
        }
        return (s.fn && s.node) || fail("the module has no " + metadata);
    }

    bool load(const struct mf_air_mesh_function *of, const struct mf_air_mesh_function *mf) {
        module = parse(mf, "mesh", "malum.stage.mesh");
        if (!module) return false;
        if (of) {
            auto other = parse(of, "object", "malum.stage.object");
            if (!other) return false;
            if (Linker::linkModules(*module, std::move(other))) return fail("the object and the mesh function do not link");
            if (!locate(object, "air.object", "malum.stage.object")) return false;
        }
        return locate(mesh, "air.mesh", "malum.stage.mesh");
    }

    const MDNode *mesh_type() {
        for (const MDOperand &a : mesh.args()->operands()) {
            const auto *n = dyn_cast<MDNode>(a);
            if (n && n->getNumOperands() > 2 && text(n->getOperand(1)) == "air.mesh") return dyn_cast<MDNode>(n->getOperand(2));
        }
        return nullptr;
    }

    /* ---- bindings: both functions have their own buffers, textures and samplers, the vertex function has one set ---- */
    template <size_t N> int place(struct mf_air_mesh_slot (&slots)[N], uint8_t stage, uint64_t slot, uint64_t count) {
        if (!count || slot + count > N) return -1;
        const auto free_at = [&](uint64_t at) {
            for (uint64_t k = 0; k < count; ++k)
                if (at + k >= N || slots[at + k].stage != MF_AIR_MESH_UNUSED) return false;
            return true;
        };
        uint64_t at = slot;
        if (!free_at(at))
            for (at = 0; at < N && !free_at(at);) ++at;
        if (at == N) return -1;
        for (uint64_t k = 0; k < count; ++k) slots[at + k] = {stage, (uint8_t)(slot + k)};
        return (int)at;
    }

    bool place_argument(const MDNode *arg, uint8_t stage, unsigned index) {
        const int at = key_at(arg, "air.location_index");
        uint64_t slot = 0, count = 1;
        if (!integer(arg->getOperand(at + 1), slot) || !integer(arg->getOperand(at + 2), count)) return fail("a binding's index is not a constant");
        const int placed = key_at(arg, "air.texture") >= 0   ? place(out->textures, stage, slot, count)
                           : key_at(arg, "air.sampler") >= 0 ? place(out->samplers, stage, slot, count)
                                                           : place(out->buffers, stage, slot, count);
        if (placed < 0) return fail("the object and the mesh function together have too many bindings");
        SmallVector<Metadata *, 16> ops(arg->op_begin(), arg->op_end());
        ops[0] = ConstantAsMetadata::get(ConstantInt::get(i32(), index));
        ops[at + 1] = ConstantAsMetadata::get(ConstantInt::get(i32(), placed));
        arguments.push_back(MDNode::get(context, ops));
        return true;
    }

    static bool bound(const MDNode *arg) {
        const int at = key_at(arg, "air.location_index");
        return at >= 0 && (unsigned)at + 2 < arg->getNumOperands();
    }

    /* The vertex function: its vertex number, the grid's size, then what either function has bound. */
    bool declare(Type *result, Metadata *outputs) {
        SmallVector<Type *, 32> types = {i32(), PointerType::get(context, AS_CONSTANT)};
        for (auto &s : out->buffers) s.stage = MF_AIR_MESH_UNUSED;
        for (auto &s : out->textures) s.stage = MF_AIR_MESH_UNUSED;
        for (auto &s : out->samplers) s.stage = MF_AIR_MESH_UNUSED;
        const auto number = [&](uint64_t v) { return ConstantAsMetadata::get(ConstantInt::get(i32(), v)); };
        const auto string = [&](StringRef s) { return MDString::get(context, s); };
        arguments.push_back(MDNode::get(context, {number(0), string("air.vertex_id"), string("air.arg_type_name"), string("uint")}));
        arguments.push_back(nullptr); /* the grid: after the others have their slots */
        for (uint8_t stage : {MF_AIR_MESH_OBJECT, MF_AIR_MESH_MESH}) {
            const Stage &s = stage == MF_AIR_MESH_OBJECT ? object : mesh;
            if (!s.fn) continue;
            for (const MDOperand &a : s.args()->operands()) {
                const auto *arg = cast<MDNode>(a);
                uint64_t index = 0;
                if (!arg->getNumOperands() || !integer(arg->getOperand(0), index) || index >= s.fn->arg_size()) return fail("malformed argument metadata");
                if (!bound(arg)) continue;
                Type *const t = s.fn->getArg(index)->getType();
                if (t->isPointerTy() && t->getPointerAddressSpace() == AS_THREADGROUP) return fail("threadgroup memory in an object or mesh function");
                if (!place_argument(arg, stage, types.size())) return false;
                types.push_back(t);
            }
        }
        struct mf_air_mesh_slot probe[31];
        memcpy(probe, out->buffers, sizeof(probe));
        const int slot = place(probe, MF_AIR_MESH_OBJECT, 30, 1);
        if (slot < 0) return fail("the object and the mesh function together have too many bindings");
        out->grid_slot = (uint8_t)slot;
        arguments[1] = MDNode::get(context, {number(1), string("air.buffer"), string("air.location_index"), number(slot), number(1), string("air.read"),
                                             string("air.address_space"), number(AS_CONSTANT), string("air.arg_type_size"), number(12),
                                             string("air.arg_type_align_size"), number(4), string("air.arg_type_name"), string("uint")});
        entry = Function::Create(FunctionType::get(result, types, false), GlobalValue::ExternalLinkage, MF_AIR_MESH_NAME, *module);
        module->getOrInsertNamedMetadata("air.vertex")
            ->addOperand(MDNode::get(context, {ValueAsMetadata::get(entry), outputs, MDNode::get(context, arguments)}));
        return true;
    }

    /* ---- calls of the two functions ---- */
    Value *fit(IRBuilder<> &b, Value *v, Type *t) {
        if (auto *want = dyn_cast<FixedVectorType>(t)) {
            SmallVector<int, 3> lanes;
            for (unsigned i = 0; i < want->getNumElements(); ++i) lanes.push_back(i);
            if (!v->getType()->isVectorTy()) v = b.CreateVectorSplat(3, v);
            v = b.CreateShuffleVector(v, lanes);
        } else if (v->getType()->isVectorTy()) {
            v = b.CreateExtractElement(v, (uint64_t)0);
        }
        return b.CreateZExtOrTrunc(v, t);
    }

    bool call(IRBuilder<> &b, const Stage &s, unsigned &next, AllocaInst *payload, Value *at, Value *size) {
        SmallVector<Value *, 32> values(s.fn->arg_size(), nullptr);
        for (const MDOperand &a : s.args()->operands()) {
            const auto *arg = cast<MDNode>(a);
            uint64_t index = 0;
            integer(arg->getOperand(0), index);
            Type *const t = s.fn->getArg(index)->getType();
            const bool conditional = arg->getNumOperands() > 3 && text(arg->getOperand(1)) == "air.function_constant";
            const StringRef kind = text(arg->getOperand(conditional ? 3 : 1));
            Value *v = nullptr;
            if (bound(arg)) v = entry->getArg(next++);
            else if (kind == "air.payload" && payload) v = b.CreateAddrSpaceCast(payload, t);
            else if (kind == "air.mesh" || kind == "air.mesh_grid_properties" || key_at(arg, "air.arg_unused") >= 0) v = Constant::getNullValue(t);
            /* one thread in each threadgroup: both count alike */
            else if (kind == "air.threadgroup_position_in_grid" || kind == "air.thread_position_in_grid") v = fit(b, at, t);
            else if (kind == "air.threadgroups_per_grid" || kind == "air.threads_per_grid") v = fit(b, size, t);
            else if (kind == "air.threads_per_threadgroup") v = fit(b, ConstantInt::get(uint3(), 1), t);
            else if (kind == "air.thread_index_in_threadgroup" || kind == "air.thread_position_in_threadgroup") v = Constant::getNullValue(t);
            else return fail("argument kind " + kind + " of an object or mesh function is not supported");
            values[index] = v;
        }
        for (unsigned i = 0; i < values.size(); ++i)
            if (!values[i]) values[i] = PoisonValue::get(s.fn->getArg(i)->getType());
        CallInst *const c = b.CreateCall(s.fn, values);
        c->setCallingConv(s.fn->getCallingConv());
        return true;
    }

    AllocaInst *memory(IRBuilder<> &b, Type *t, uint64_t count) { return b.CreateAlloca(count ? ArrayType::get(t, count) : t); }

    /* The private memory the payload got has address space 0; what the two functions do with it still says 6. */
    bool retype(Value *v, SmallPtrSetImpl<Value *> &seen) {
        if (!seen.insert(v).second) return true;
        Type *const plain = PointerType::get(context, 0);
        v->mutateType(plain);
        for (Use &u : make_early_inc_range(v->uses())) {
            auto *i = cast<Instruction>(u.getUser());
            if (isa<GetElementPtrInst>(i) || isa<BitCastInst>(i) || isa<PHINode>(i) || isa<SelectInst>(i)) {
                for (Use &o : i->operands())
                    if (isa<Constant>(o) && o->getType()->isPointerTy() && o->getType()->getPointerAddressSpace() == AS_PAYLOAD)
                        o.set(isa<UndefValue>(o) ? cast<Constant>(PoisonValue::get(plain)) : Constant::getNullValue(plain));
                if (!retype(i, seen)) return false;
            } else if (auto *m = dyn_cast<MemIntrinsic>(i)) {
                again.insert(m); /* made again once every pointer of it has its new type */
            } else if (i->isLifetimeStartOrEnd()) {
                i->eraseFromParent();
            } else if (isa<LoadInst>(i) || (isa<StoreInst>(i) && u.getOperandNo() == 1)) {
                i->setMetadata(LLVMContext::MD_tbaa, nullptr); /* the two functions may declare the payload differently */
            } else {
                return fail("the payload's address is used in a way that is not supported");
            }
        }
        return true;
    }
    SmallPtrSet<MemIntrinsic *, 8> again;

    /* Inlined, the two functions' writes can name the vertex function's memory. Nothing is simplified before they do: to LLVM nobody has written there. */
    bool inline_calls() {
        for (unsigned depth = 0; depth < 64; ++depth) {
            SmallVector<CallBase *, 32> calls;
            for (Instruction &i : instructions(*entry))
                if (auto *c = dyn_cast<CallBase>(&i))
                    if (c->getCalledFunction() && !c->getCalledFunction()->isDeclaration()) calls.push_back(c);
            if (calls.empty()) return true;
            for (CallBase *c : calls) {
                InlineFunctionInfo info;
                if (!InlineFunction(*c, info).isSuccess()) return fail("a function called by an object or mesh function cannot be inlined");
            }
        }
        return fail("an object or mesh function calls itself");
    }

    bool private_payload() {
        SmallVector<AddrSpaceCastInst *, 4> casts;
        for (Instruction &i : instructions(*entry))
            if (auto *c = dyn_cast<AddrSpaceCastInst>(&i))
                if (c->getDestAddressSpace() == AS_PAYLOAD) casts.push_back(c);
        SmallPtrSet<Value *, 32> seen;
        for (AddrSpaceCastInst *c : casts) {
            if (!retype(c, seen)) return false;
            c->replaceAllUsesWith(c->getPointerOperand());
            c->eraseFromParent();
        }
        for (MemIntrinsic *m : again) {
            IRBuilder<> b(m);
            if (auto *c = dyn_cast<MemTransferInst>(m))
                b.CreateMemMove(c->getRawDest(), c->getDestAlign(), c->getRawSource(), c->getSourceAlign(), c->getLength(), c->isVolatile());
            else
                b.CreateMemSet(m->getRawDest(), cast<MemSetInst>(m)->getValue(), m->getLength(), m->getDestAlign(), m->isVolatile());
            m->eraseFromParent();
        }
        return true;
    }

    bool build(uint32_t stated);
    bool grid_limit(uint32_t stated);
    bool replace_writes(StringMap<Output> &outputs, AllocaInst *indices, AllocaInst *count, AllocaInst *culled, AllocaInst *started);
};

/* How many mesh threadgroups an object threadgroup starts at most. */
bool Converter::grid_limit(uint32_t stated) {
    uint64_t attribute = 0, most = 0;
    for (unsigned i = 3; i < object.node->getNumOperands(); ++i)
        if (const auto *n = dyn_cast_or_null<MDNode>(object.node->getOperand(i).get())) number_after(n, "air.max_mesh_work_groups", attribute);
    bool constant = true;
    for (Function &f : *module)
        for (Instruction &i : instructions(f)) {
            auto *const c = dyn_cast<CallInst>(&i);
            const Function *const callee = c ? c->getCalledFunction() : nullptr;
            if (!callee || callee->getName() != "air.set_threadgroups_per_grid_mesh_properties") continue;
            const auto *const size = dyn_cast<Constant>(c->getArgOperand(1));
            uint64_t n = 1;
            for (unsigned k = 0; size && k < 3; ++k) {
                const auto *const e = dyn_cast_or_null<ConstantInt>(size->getAggregateElement(k));
                constant &= e != nullptr;
                n *= e ? std::min<uint64_t>(e->getZExtValue(), 1024) : 1;
            }
            constant &= size != nullptr;
            most = std::max(most, n);
        }
    const uint64_t n = constant ? most : attribute ? attribute : stated;
    if (!n && !constant) return fail("the object function does not say how many mesh threadgroups it starts at most");
    if (n > 1024) return fail("more than 1024 mesh threadgroups for each object threadgroup");
    grids = std::max<uint64_t>(n, 1);
    return true;
}

/* air.set_*: what the mesh and the object function say about their result goes to private memory. */
bool Converter::replace_writes(StringMap<Output> &outputs, AllocaInst *indices, AllocaInst *count, AllocaInst *culled, AllocaInst *started) {
    SmallVector<CallInst *, 64> calls;
    for (Instruction &i : instructions(*entry))
        if (auto *c = dyn_cast<CallInst>(&i))
            if (c->getCalledFunction() && c->getCalledFunction()->getName().starts_with("air.set_")) calls.push_back(c);
    for (CallInst *c : calls) {
        IRBuilder<> b(c);
        StringRef name = c->getCalledFunction()->getName().drop_front(strlen("air.set_"));
        const auto arg = [&](unsigned i) { return c->getArgOperand(i); };
        const auto store = [&](AllocaInst *to, Value *at, Value *v) {
            if (to) b.CreateStore(v, b.CreateInBoundsGEP(to->getAllocatedType(), to, {b.getInt32(0), at}));
        };
        const auto output = [&](const Twine &key) {
            const auto it = outputs.find(key.str());
            return it == outputs.end() ? nullptr : it->second.memory;
        };
        uint64_t member = 0;
        const auto numbered = [&](StringRef key) { /* (mesh, member, vertex or primitive, value) */
            const auto *const n = dyn_cast<ConstantInt>(arg(1));
            if (!n) return fail("the member a mesh function writes is not a constant");
            member = n->getZExtValue();
            AllocaInst *const to = output(key + Twine(member));
            if (to && cast<ArrayType>(to->getAllocatedType())->getElementType() != arg(3)->getType()) return fail("a mesh output has two types");
            store(to, arg(2), arg(3));
            return true;
        };
        if (name == "threadgroups_per_grid_mesh_properties") {
            if (started) b.CreateStore(arg(1), started);
        } else if (name == "primitive_count_mesh") {
            b.CreateStore(arg(1), count);
        } else if (name == "index_mesh") {
            store(indices, arg(1), b.CreateZExt(arg(2), i32()));
        } else if (name.starts_with("indices_mesh.")) {
            const unsigned n = cast<FixedVectorType>(arg(2)->getType())->getNumElements();
            for (unsigned k = 0; k < n; ++k)
                store(indices, b.CreateAdd(arg(1), b.getInt32(k)), b.CreateZExt(b.CreateExtractElement(arg(2), (uint64_t)k), i32()));
        } else if (name == "position_mesh") {
            store(output("air.position"), arg(1), arg(2));
        } else if (name == "point_size_mesh") {
            store(output("air.point_size"), arg(1), arg(2));
        } else if (name == "clip_distance_mesh") {
            if (AllocaInst *const to = output("air.clip_distance"))
                b.CreateStore(arg(3), b.CreateInBoundsGEP(to->getAllocatedType(), to, {b.getInt32(0), arg(2), arg(1)}));
        } else if (name.starts_with("vertex_data_mesh.")) {
            if (!numbered("v")) return false;
        } else if (name.starts_with("primitive_data_mesh.")) {
            if (!numbered("p")) return false;
        } else if (name == "primitive_id_mesh") {
            store(output("air.primitive_id"), arg(1), arg(2));
        } else if (name == "primitive_culled_mesh") {
            store(culled, arg(1), b.CreateZExt(arg(2), i32()));
        } else if (name.starts_with("render_target_array_index_mesh.")) {
            store(output("air.render_target_array_index"), arg(1), b.CreateZExtOrTrunc(arg(2), i32()));
        } else {
            return fail("air.set_" + name + " is not supported");
        }
        c->eraseFromParent();
    }
    return true;
}

bool Converter::build(uint32_t stated) {
    const MDNode *const type = mesh_type();
    if (!type || type->getNumOperands() < 6 || !integer(type->getOperand(3), max_vertices) || !integer(type->getOperand(4), max_primitives) ||
        !isa_and_nonnull<MDNode>(type->getOperand(1).get()) || !isa_and_nonnull<MDNode>(type->getOperand(2).get()))
        return fail("the mesh function's output type is not understood");
    const StringRef topology = text(type->getOperand(5));
    corners = topology == "air.triangle" ? 3 : topology == "air.line" ? 2 : topology == "air.point" ? 1 : 0;
    if (!corners || !max_vertices || max_vertices > MAX_MESH_VERTICES || !max_primitives || max_primitives > MAX_MESH_PRIMITIVES)
        return fail("the mesh function's output type is not understood");
    out->primitive = corners == 3 ? 3 : corners - 1;
    if (object.fn && !grid_limit(stated)) return false;
    const uint64_t per_mesh = max_primitives * corners;
    if (per_mesh * grids > UINT32_MAX / 1024) return fail("the mesh threadgroups have too many vertices");
    out->vertices = (uint32_t)(per_mesh * grids);
    out->grids = grids;
    out->has_object = object.fn != nullptr;

    /* the vertex function's result: every vertex and primitive output */
    struct Member {
        std::string key;
        Type *type;
        bool primitive;
    };
    SmallVector<Member, 32> members;
    SmallVector<Metadata *, 32> described;
    bool has_culled = false, has_position = false;
    const auto value_type = [&](StringRef prefix, uint64_t n) -> Type * { /* of member n, from the call that writes it */
        for (Function &f : *module)
            if (f.getName().starts_with(prefix))
                for (User *u : f.users())
                    if (auto *c = dyn_cast<CallInst>(u))
                        if (auto *k = dyn_cast<ConstantInt>(c->getArgOperand(1)))
                            if (k->getZExtValue() == n) return c->getArgOperand(3)->getType();
        return nullptr;
    };
    for (const bool primitive : {false, true})
        for (const MDOperand &o : cast<MDNode>(type->getOperand(primitive ? 2 : 1))->operands()) {
            auto *const n = cast<MDNode>(o);
            const StringRef kind = text(n->getOperand(0));
            Type *const f32 = Type::getFloatTy(context);
            uint64_t number = 0;
            if (kind == "air.position") {
                members.push_back({"air.position", FixedVectorType::get(f32, 4), false});
                described.push_back(n);
                has_position = true;
            } else if (kind == "air.point_size") {
                members.push_back({"air.point_size", f32, false});
                described.push_back(n);
            } else if (kind == "air.clip_distance") {
                if (!number_after(n, "air.clip_distance_array_size", number) || !number) return fail("unsupported clip distance array");
                members.push_back({"air.clip_distance", ArrayType::get(f32, number), false});
                described.push_back(n);
            } else if (kind == "air.mesh_vertex_data" || kind == "air.mesh_primitive_data") {
                if (n->getNumOperands() < 3 || !integer(n->getOperand(1), number)) return fail("the mesh function's output type is not understood");
                Type *const t = value_type(primitive ? "air.set_primitive_data_mesh." : "air.set_vertex_data_mesh.", number);
                if (!t) continue; /* never written */
                members.push_back({(primitive ? "p" : "v") + std::to_string(number), t, primitive});
                SmallVector<Metadata *, 8> ops = {MDString::get(context, "air.vertex_output")};
                ops.append(n->op_begin() + 2, n->op_end());
                described.push_back(MDNode::get(context, ops));
            } else if (kind == "air.primitive_id") {
                /* the fragment function's [[primitive_id]] is the one the mesh function gives: bind_args looks for this name */
                members.push_back({"air.primitive_id", i32(), true});
                described.push_back(MDNode::get(context, {MDString::get(context, "air.vertex_output"), MDString::get(context, "air.primitive_id")}));
            } else if (kind == "air.render_target_array_index") {
                members.push_back({"air.render_target_array_index", i32(), true});
                described.push_back(n);
            } else if (kind == "air.primitive_culled") {
                has_culled = true;
            } else {
                return fail("mesh output " + kind + " is not supported");
            }
        }
    if (!has_position) return fail("the mesh function has no position");
    SmallVector<Type *, 32> types;
    for (const Member &m : members) types.push_back(m.type);
    auto *const result = StructType::get(context, types);
    if (!declare(result, MDNode::get(context, described))) return false;

    BasicBlock *const first = BasicBlock::Create(context, "", entry), *const run = BasicBlock::Create(context, "", entry),
                     *const last = BasicBlock::Create(context, "", entry);
    IRBuilder<> b(first);
    StringMap<Output> outputs;
    for (const Member &m : members) outputs[m.key] = {memory(b, m.type, m.primitive ? max_primitives : max_vertices), m.primitive};
    AllocaInst *const indices = memory(b, i32(), per_mesh), *const count = memory(b, i32(), 0);
    AllocaInst *const culled = has_culled ? memory(b, i32(), max_primitives) : nullptr;
    AllocaInst *const started = object.fn ? memory(b, uint3(), 0) : nullptr;
    AllocaInst *payload = nullptr;
    for (const Stage *s : {&object, &mesh})
        for (const MDOperand &a : s->fn ? s->args()->operands() : ArrayRef<MDOperand>()) {
            uint64_t size = 0;
            if (key_at(cast<MDNode>(a), "air.payload") < 0 || payload) continue;
            if (!object.fn) return fail("a payload without an object function");
            if (!number_after(cast<MDNode>(a), "air.arg_type_size", size) || !size || size > MAX_PAYLOAD) return fail("the payload's size is not known");
            payload = memory(b, Type::getInt8Ty(context), size);
            payload->setAlignment(Align(16));
        }
    b.CreateStore(b.getInt32(0), count);
    if (started) b.CreateStore(Constant::getNullValue(uint3()), started);

    /* which threadgroup, and which corner of its mesh */
    grid = PoisonValue::get(uint3());
    for (unsigned k = 0; k < 3; ++k)
        grid = b.CreateInsertElement(grid, b.CreateAlignedLoad(i32(), b.CreateConstInBoundsGEP1_32(i32(), entry->getArg(1), k), Align(4)), (uint64_t)k);
    const auto position = [&](Value *n, Value *size) { /* of threadgroup n of a grid; its size is not 0 here, but LLVM cannot know */
        const auto side = [&](uint64_t k) { return b.CreateBinaryIntrinsic(Intrinsic::umax, b.CreateExtractElement(size, k), b.getInt32(1)); };
        Value *const row = b.CreateUDiv(n, side(0));
        Value *v = b.CreateInsertElement(PoisonValue::get(uint3()), b.CreateURem(n, side(0)), (uint64_t)0);
        v = b.CreateInsertElement(v, b.CreateURem(row, side(1)), (uint64_t)1);
        return b.CreateInsertElement(v, b.CreateUDiv(row, side(1)), (uint64_t)2);
    };
    Value *const vertex = entry->getArg(0);
    Value *const corner = b.CreateURem(vertex, b.getInt32((uint32_t)per_mesh));
    Value *const number = b.CreateUDiv(vertex, b.getInt32((uint32_t)per_mesh));
    group = position(b.CreateUDiv(number, b.getInt32(grids)), grid);
    unsigned next = 2;
    if (object.fn) {
        if (!call(b, object, next, payload, group, grid)) return false;
        mesh_grid = b.CreateLoad(uint3(), started);
        Value *const nth = b.CreateURem(number, b.getInt32(grids));
        Value *const total = b.CreateMul(b.CreateMul(b.CreateExtractElement(mesh_grid, (uint64_t)0), b.CreateExtractElement(mesh_grid, (uint64_t)1)),
                                         b.CreateExtractElement(mesh_grid, (uint64_t)2));
        mesh_group = grids == 1 ? Constant::getNullValue(uint3()) : position(nth, mesh_grid);
        b.CreateCondBr(b.CreateICmpULT(nth, total), run, last);
    } else {
        mesh_grid = grid, mesh_group = group;
        b.CreateBr(run);
    }
    b.SetInsertPoint(run);
    if (!call(b, mesh, next, payload, mesh_group, mesh_grid)) return false;
    b.CreateBr(last);

    b.SetInsertPoint(last);
    const auto element = [&](AllocaInst *from, Value *at) {
        Type *const t = cast<ArrayType>(from->getAllocatedType())->getElementType();
        return b.CreateLoad(t, b.CreateInBoundsGEP(from->getAllocatedType(), from, {b.getInt32(0), at}));
    };
    Value *const nth = b.CreateUDiv(corner, b.getInt32(corners));
    Value *made = b.CreateICmpULT(nth, b.CreateLoad(i32(), count));
    BasicBlock *const fetch = BasicBlock::Create(context, "", entry), *const done = BasicBlock::Create(context, "", entry);
    b.CreateCondBr(made, fetch, done);
    b.SetInsertPoint(fetch);
    Value *const from = element(indices, corner);
    Value *kept = b.getTrue();
    if (culled) kept = b.CreateICmpEQ(element(culled, nth), b.getInt32(0));
    Constant *const two = ConstantFP::get(Type::getFloatTy(context), 2), *const one = ConstantFP::get(Type::getFloatTy(context), 1);
    Constant *const outside = ConstantVector::get({two, two, two, one});
    struct Part { /* of the result: a member, or an element of one that is an array */
        SmallVector<unsigned, 2> at;
        Value *value, *nothing;
    };
    SmallVector<Part, 32> parts;
    for (unsigned i = 0; i < members.size(); ++i) {
        AllocaInst *const m = outputs[members[i].key].memory;
        if (auto *const array = dyn_cast<ArrayType>(members[i].type)) {
            Type *const t = array->getElementType();
            for (unsigned k = 0; k < array->getNumElements(); ++k)
                parts.push_back({{i, k}, b.CreateLoad(t, b.CreateInBoundsGEP(m->getAllocatedType(), m, {b.getInt32(0), from, b.getInt32(k)})), Constant::getNullValue(t)});
        } else if (members[i].key == "air.position") {
            parts.push_back({{i}, b.CreateSelect(kept, element(m, from), outside), outside});
        } else {
            parts.push_back({{i}, element(m, members[i].primitive ? nth : from), Constant::getNullValue(members[i].type)});
        }
    }
    b.CreateBr(done);
    b.SetInsertPoint(done);
    for (Part &p : parts) {
        PHINode *const either = b.CreatePHI(p.value->getType(), 2);
        either->addIncoming(p.value, fetch);
        either->addIncoming(p.nothing, last);
        p.value = either;
    }
    Value *values = PoisonValue::get(result);
    for (unsigned k = 0; k < parts.size(); ++k) { /* an array whole: air2nir takes no value put into a member of a member */
        const unsigned i = parts[k].at[0];
        if (parts[k].at.size() == 1) {
            values = b.CreateInsertValue(values, parts[k].value, i);
            continue;
        }
        Value *array = PoisonValue::get(members[i].type);
        for (;; ++k) {
            array = b.CreateInsertValue(array, parts[k].value, parts[k].at[1]);
            if (k + 1 == parts.size() || parts[k + 1].at[0] != i) break;
        }
        values = b.CreateInsertValue(values, array, i);
    }
    b.CreateRet(values);

    for (const char *md : {"air.object", "air.mesh"})
        if (NamedMDNode *const n = module->getNamedMetadata(md)) n->eraseFromParent();
    if (!inline_calls() || !private_payload() || !replace_writes(outputs, indices, count, culled, started)) return false;
    for (Function *f : {object.fn, mesh.fn})
        if (f) f->setLinkage(GlobalValue::InternalLinkage);
    for (bool erased = true; erased;) {
        erased = false;
        for (Function &f : make_early_inc_range(*module))
            if (f.hasLocalLinkage() && !f.isDeclaration() && f.use_empty()) f.eraseFromParent(), erased = true;
    }
    return true;
}

} // namespace

extern "C" int mf_air_mesh_to_vertex(const struct mf_air_mesh_function *object, const struct mf_air_mesh_function *mesh, uint32_t grids,
                                     struct mf_air_mesh *out, char *err, size_t err_size) {
    memset(out, 0, sizeof(*out));
    Converter c;
    c.out = out;
    bool ok = c.load(object, mesh) && c.build(grids);
    if (ok) {
        std::string problem;
        raw_string_ostream os(problem);
        if (verifyModule(*c.module, &os)) ok = c.fail("the joined functions are not valid: " + os.str());
    }
    if (ok) {
        SmallVector<char, 0> bytes;
        raw_svector_ostream os(bytes);
        WriteBitcodeToFile(*c.module, os);
        out->bitcode = malloc(bytes.size());
        out->size = bytes.size();
        if (out->bitcode) memcpy(out->bitcode, bytes.data(), bytes.size());
        else ok = c.fail("out of memory");
    }
    if (!ok) snprintf(err, err_size, "%s", c.why.c_str());
    return ok;
}
