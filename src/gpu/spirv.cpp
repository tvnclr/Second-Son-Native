// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/spirv.h"

#include <bit>

namespace Spirv {
namespace {

constexpr u32 kMagic = 0x07230203;
constexpr u32 kVersion = 0x00010600; // SPIR-V 1.6, the version Vulkan 1.3 takes

void Emit(std::vector<u32>& out, spv::Op op, std::initializer_list<u32> operands) {
    out.push_back(static_cast<u32>(op) | (static_cast<u32>(operands.size() + 1) << 16));
    out.insert(out.end(), operands);
}

// A string as the format stores it: UTF-8 bytes, a terminating zero, padded to whole words.
void AppendString(std::vector<u32>& out, std::string_view text) {
    u32 word = 0;
    u32 shift = 0;
    for (const char c : text) {
        word |= static_cast<u32>(static_cast<u8>(c)) << shift;
        shift += 8;
        if (shift == 32) {
            out.push_back(word);
            word = 0;
            shift = 0;
        }
    }
    out.push_back(word); // holds the terminating zero
}

void EmitWithString(std::vector<u32>& out, spv::Op op, std::initializer_list<u32> before,
                    std::string_view text, const std::vector<u32>& after = {}) {
    const size_t start = out.size();
    out.push_back(0);
    out.insert(out.end(), before);
    AppendString(out, text);
    out.insert(out.end(), after.begin(), after.end());
    out[start] = static_cast<u32>(op) | (static_cast<u32>(out.size() - start) << 16);
}

} // namespace

Module::Module() {
    Capability(spv::CapabilityShader);
    glsl_ = NewId();
}

void Module::Capability(spv::Capability capability) {
    for (size_t i = 1; i < capabilities_.size(); i += 2) {
        if (capabilities_[i] == static_cast<u32>(capability)) {
            return;
        }
    }
    Emit(capabilities_, spv::OpCapability, {static_cast<u32>(capability)});
}

// A type or constant: the same request always gives the same id.
Id Module::Declared(spv::Op op, std::initializer_list<u32> operands, bool has_type_operand) {
    std::vector<u32> key;
    key.push_back(static_cast<u32>(op));
    key.insert(key.end(), operands);
    const auto found = declared_.find(key);
    if (found != declared_.end()) {
        return found->second;
    }
    const Id id = NewId();
    declarations_.push_back(static_cast<u32>(op) | (static_cast<u32>(operands.size() + 2) << 16));
    if (has_type_operand) { // constants: the type comes before the result id
        declarations_.push_back(*operands.begin());
        declarations_.push_back(id);
        declarations_.insert(declarations_.end(), operands.begin() + 1, operands.end());
    } else {
        declarations_.push_back(id);
        declarations_.insert(declarations_.end(), operands);
    }
    declared_.emplace(std::move(key), id);
    return id;
}

Id Module::Void() { return Declared(spv::OpTypeVoid, {}, false); }
Id Module::Bool() { return Declared(spv::OpTypeBool, {}, false); }
Id Module::Uint() { return Declared(spv::OpTypeInt, {32, 0}, false); }
Id Module::Int() { return Declared(spv::OpTypeInt, {32, 1}, false); }
Id Module::Float() { return Declared(spv::OpTypeFloat, {32}, false); }
Id Module::Vector(Id component, u32 count) { return Declared(spv::OpTypeVector, {component, count}, false); }
Id Module::Array(Id element, u32 length) { return Declared(spv::OpTypeArray, {element, ConstU(length)}, false); }
Id Module::RuntimeArray(Id element) { return Declared(spv::OpTypeRuntimeArray, {element}, false); }
Id Module::Pointer(spv::StorageClass storage, Id type) {
    return Declared(spv::OpTypePointer, {static_cast<u32>(storage), type}, false);
}

Id Module::Struct(std::initializer_list<Id> members) {
    const Id id = NewId();
    declarations_.push_back(static_cast<u32>(spv::OpTypeStruct) |
                            (static_cast<u32>(members.size() + 2) << 16));
    declarations_.push_back(id);
    declarations_.insert(declarations_.end(), members);
    return id;
}

Id Module::ConstU(u32 value) { return Declared(spv::OpConstant, {Uint(), value}, true); }
Id Module::ConstI(s32 value) { return Declared(spv::OpConstant, {Int(), static_cast<u32>(value)}, true); }
Id Module::ConstF(float value) { return Declared(spv::OpConstant, {Float(), std::bit_cast<u32>(value)}, true); }
Id Module::ConstBool(bool value) {
    return Declared(value ? spv::OpConstantTrue : spv::OpConstantFalse, {Bool()}, true);
}

Id Module::ConstComposite(Id type, std::initializer_list<Id> parts) {
    std::vector<u32> key;
    key.push_back(static_cast<u32>(spv::OpConstantComposite));
    key.push_back(type);
    key.insert(key.end(), parts);
    const auto found = declared_.find(key);
    if (found != declared_.end()) {
        return found->second;
    }
    const Id id = NewId();
    declarations_.push_back(static_cast<u32>(spv::OpConstantComposite) |
                            (static_cast<u32>(parts.size() + 3) << 16));
    declarations_.push_back(type);
    declarations_.push_back(id);
    declarations_.insert(declarations_.end(), parts);
    declared_.emplace(std::move(key), id);
    return id;
}

Id Module::Global(Id type, spv::StorageClass storage) {
    const Id pointer = Pointer(storage, type);
    const Id id = NewId();
    Emit(declarations_, spv::OpVariable, {pointer, id, static_cast<u32>(storage)});
    globals_.push_back(id);
    return id;
}

void Module::Decorate(Id target, spv::Decoration decoration, std::initializer_list<u32> operands) {
    decorations_.push_back(static_cast<u32>(spv::OpDecorate) |
                           (static_cast<u32>(operands.size() + 3) << 16));
    decorations_.push_back(target);
    decorations_.push_back(static_cast<u32>(decoration));
    decorations_.insert(decorations_.end(), operands);
}

void Module::MemberDecorate(Id type, u32 member, spv::Decoration decoration,
                            std::initializer_list<u32> operands) {
    decorations_.push_back(static_cast<u32>(spv::OpMemberDecorate) |
                           (static_cast<u32>(operands.size() + 4) << 16));
    decorations_.push_back(type);
    decorations_.push_back(member);
    decorations_.push_back(static_cast<u32>(decoration));
    decorations_.insert(decorations_.end(), operands);
}

void Module::Name(Id id, std::string_view name) { EmitWithString(names_, spv::OpName, {id}, name); }

void Module::EntryPoint(spv::ExecutionModel model, Id function, std::string_view name) {
    EmitWithString(entry_points_, spv::OpEntryPoint, {static_cast<u32>(model), function}, name,
                   globals_);
}

void Module::ExecutionMode(Id function, spv::ExecutionMode mode, std::initializer_list<u32> operands) {
    modes_.push_back(static_cast<u32>(spv::OpExecutionMode) |
                     (static_cast<u32>(operands.size() + 3) << 16));
    modes_.push_back(function);
    modes_.push_back(static_cast<u32>(mode));
    modes_.insert(modes_.end(), operands);
}

Id Module::BeginFunction(Id result_type, std::initializer_list<Id> parameter_types,
                         std::vector<Id>* parameters) {
    std::vector<u32> key;
    key.push_back(static_cast<u32>(spv::OpTypeFunction));
    key.push_back(result_type);
    key.insert(key.end(), parameter_types);
    Id function_type;
    const auto found = declared_.find(key);
    if (found != declared_.end()) {
        function_type = found->second;
    } else {
        function_type = NewId();
        declarations_.push_back(static_cast<u32>(spv::OpTypeFunction) |
                                (static_cast<u32>(parameter_types.size() + 3) << 16));
        declarations_.push_back(function_type);
        declarations_.push_back(result_type);
        declarations_.insert(declarations_.end(), parameter_types);
        declared_.emplace(std::move(key), function_type);
    }
    const Id function = NewId();
    Emit(functions_, spv::OpFunction,
         {result_type, function, static_cast<u32>(spv::FunctionControlMaskNone), function_type});
    for (const Id type : parameter_types) {
        const Id parameter = NewId();
        Emit(functions_, spv::OpFunctionParameter, {type, parameter});
        if (parameters != nullptr) {
            parameters->push_back(parameter);
        }
    }
    entry_label_ = NewId();
    locals_.clear();
    prologue_.clear();
    body_.clear();
    code_ = &body_;
    return function;
}

void Module::EndFunction() {
    Emit(functions_, spv::OpLabel, {entry_label_});
    functions_.insert(functions_.end(), locals_.begin(), locals_.end());
    functions_.insert(functions_.end(), prologue_.begin(), prologue_.end());
    functions_.insert(functions_.end(), body_.begin(), body_.end());
    Emit(functions_, spv::OpFunctionEnd, {});
}

Id Module::Local(Id type, Id initializer) {
    const Id pointer = Pointer(spv::StorageClassFunction, type);
    const Id id = NewId();
    if (initializer != 0) {
        Emit(locals_, spv::OpVariable,
             {pointer, id, static_cast<u32>(spv::StorageClassFunction), initializer});
    } else {
        Emit(locals_, spv::OpVariable, {pointer, id, static_cast<u32>(spv::StorageClassFunction)});
    }
    return id;
}

void Module::SelectPrologue(bool prologue) { code_ = prologue ? &prologue_ : &body_; }

void Module::Label(Id label) { Emit(*code_, spv::OpLabel, {label}); }

Id Module::Op(spv::Op op, Id type, std::initializer_list<u32> operands) {
    const Id id = NewId();
    code_->push_back(static_cast<u32>(op) | (static_cast<u32>(operands.size() + 3) << 16));
    code_->push_back(type);
    code_->push_back(id);
    code_->insert(code_->end(), operands);
    return id;
}

Id Module::Op(spv::Op op, Id type, const std::vector<u32>& operands) {
    const Id id = NewId();
    code_->push_back(static_cast<u32>(op) | (static_cast<u32>(operands.size() + 3) << 16));
    code_->push_back(type);
    code_->push_back(id);
    code_->insert(code_->end(), operands.begin(), operands.end());
    return id;
}

void Module::Do(spv::Op op, std::initializer_list<u32> operands) { Emit(*code_, op, operands); }

void Module::Do(spv::Op op, const std::vector<u32>& operands) {
    code_->push_back(static_cast<u32>(op) | (static_cast<u32>(operands.size() + 1) << 16));
    code_->insert(code_->end(), operands.begin(), operands.end());
}

Id Module::Ext(GLSLstd450 instruction, Id type, std::initializer_list<u32> operands) {
    const Id id = NewId();
    code_->push_back(static_cast<u32>(spv::OpExtInst) |
                     (static_cast<u32>(operands.size() + 5) << 16));
    code_->push_back(type);
    code_->push_back(id);
    code_->push_back(glsl_);
    code_->push_back(static_cast<u32>(instruction));
    code_->insert(code_->end(), operands);
    return id;
}

std::vector<u32> Module::Assemble() const {
    std::vector<u32> out = {kMagic, kVersion, 0, next_id_, 0};
    out.insert(out.end(), capabilities_.begin(), capabilities_.end());
    EmitWithString(out, spv::OpExtInstImport, {glsl_}, "GLSL.std.450");
    Emit(out, spv::OpMemoryModel, {static_cast<u32>(spv::AddressingModelLogical),
                                   static_cast<u32>(spv::MemoryModelGLSL450)});
    for (const std::vector<u32>* section :
         {&entry_points_, &modes_, &names_, &decorations_, &declarations_, &functions_}) {
        out.insert(out.end(), section->begin(), section->end());
    }
    return out;
}

} // namespace Spirv
