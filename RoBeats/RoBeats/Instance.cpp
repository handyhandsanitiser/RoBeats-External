#include "Instance.h"
#include <queue>

vector<uintptr_t> Instance::_getChildren() const {
    vector<uintptr_t> children;
    if (!addr)
        return children;

    // Roblox children: instance+0x70 -> vector{ begin, end, capacity },
    // each entry is a 16-byte shared_ptr (instance pointer first).
    uintptr_t vectorStart = Read<uintptr_t>(addr + Offsets::InstanceChildrenStart);
    if (!vectorStart)
        return children;

    uintptr_t begin = Read<uintptr_t>(vectorStart);
    uintptr_t end = Read<uintptr_t>(vectorStart + Offsets::InstanceChildrenEnd);
    if (!begin || end <= begin)
        return children;

    size_t stride = Offsets::InstanceChildrenStride ? Offsets::InstanceChildrenStride : 16;
    size_t count = (end - begin) / stride;
    if (count == 0 || count > 20000)
        count = count > 20000 ? 20000 : 0;

    vector<unsigned char> buffer(count * stride);
    if (count && ReadRaw(begin, buffer.data(), buffer.size())) {
        children.reserve(count);
        for (size_t i = 0; i < count; i++) {
            uintptr_t child = *reinterpret_cast<uintptr_t*>(&buffer[i * stride]);
            if (child)
                children.push_back(child);
        }
    }

    return children;
}

Instance Instance::GetParent() const {
    return { Read<uintptr_t>(addr + Offsets::InstanceParent) };
}

string Instance::GetName() const {
    uintptr_t container = Read<uintptr_t>(addr + Offsets::InstanceNameContainer);
    if (!container)
        return "";
    return ReadString(container + Offsets::InstanceName);
}

string Instance::GetClass() const {
    uintptr_t descriptor = Read<uintptr_t>(addr + Offsets::InstanceClassDescriptor);
    if (!descriptor)
        return "";
    uintptr_t nameString = Read<uintptr_t>(descriptor + Offsets::InstanceClassName);
    return ReadString(nameString);
}

vector<Instance> Instance::GetDescendants() const {
    vector<Instance> descendants;
    std::queue<uintptr_t> traverse;

    for (uintptr_t child : _getChildren())
        traverse.push(child);

    while (!traverse.empty()) {
        Instance inst{ traverse.front() };
        traverse.pop();
        descendants.push_back(inst);

        for (uintptr_t child : inst._getChildren())
            traverse.push(child);
    }

    return descendants;
}

Instance Instance::FindFirstChild(string name, bool recursive) const {
    for (uintptr_t child : _getChildren()) {
        Instance inst(child);

        if (inst.GetName() == name)
            return inst;

        if (recursive) {
            Instance found = inst.FindFirstChild(name, true);
            if (found.GetAddress() > 0)
                return found;
        }
    }

    return { 0 };
}

Instance Instance::FindFirstChildOfClass(string className) const {
    for (uintptr_t child : _getChildren()) {
        Instance inst(child);
        if (inst.GetClass() == className)
            return inst;
    }

    return { 0 };
}

uintptr_t Instance::GetAddress() const {
    return addr;
}
