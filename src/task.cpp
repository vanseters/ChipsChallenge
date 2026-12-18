// Cooperative multitasking between Windows programs (the launcher starts the games with WinExec).
#include <algorithm>
#include <cstring>

#include "emu.h"
#include "vfs.h"

namespace w16 {

void Emu::saveCpu(CpuState& st) {
    CPU& c = *cpu;
    memcpy(st.r, c.r, sizeof st.r);
    st.eip = c.eip;
    st.flags = c.flags;
    for (int i = 0; i < 6; i++) st.s[i] = c.s[i];
    st.fpu = c.fpu;
    st.halted = c.halted;
    st.fault = c.fault;
    st.depth = c.depth;
    st.skipReturn = skipReturn;
}

void Emu::loadCpu(const CpuState& st) {
    CPU& c = *cpu;
    memcpy(c.r, st.r, sizeof st.r);
    c.eip = st.eip;
    c.flags = st.flags;
    for (int i = 0; i < 6; i++) {
        // reload descriptors: segments may have moved while the task was suspended
        if (mem->desc(st.s[i].sel) || (st.s[i].sel >> 3) == 0) c.loadSeg(i, st.s[i].sel);
        else c.s[i] = cpu::SegReg{};
    }
    c.fpu = st.fpu;
    c.halted = st.halted;
    c.fault = st.fault;
    c.depth = st.depth;
    skipReturn = st.skipReturn;
}

void Emu::enterTask(Task* t) {
    current = t;
    mainModule = t->module;
    exePath = t->module->path;
    dgroup = t->dgroup;
    hModule = t->module->hModule;
    pspSel = t->pspSel;
    envSel = t->envSel;
    scratchSel = t->scratchSel;
    scratchTop = t->scratchTop;
    g_vfs.curDrive = t->curDrive;
    g_vfs.curDir = t->curDir;
}

static void leaveTask(Emu& e, Task* t) {
    e.saveCpu(t->ctx);
    t->scratchTop = e.scratchTop;
    t->curDrive = g_vfs.curDrive;
    t->curDir = g_vfs.curDir;
}

Task* Emu::taskByHandle(uint16_t h) {
    for (auto& t : tasks)
        if (t->hTask == h && !t->finished) return t.get();
    return nullptr;
}

int Emu::liveTasks() const {
    int n = 0;
    for (auto& t : tasks) if (!t->finished) n++;
    return n;
}

void Emu::switchTo(Task* t) {
    Task* me = current;
    if (!t || t == me || t->finished) return;
    leaveTask(*this, me);
    {
        std::unique_lock<std::mutex> lk(taskMx);
        current = t;
        taskCv.notify_all();
        taskCv.wait(lk, [&] { return current == me; });
    }
    loadCpu(me->ctx);
    enterTask(me);
    servePending(me);
}

void Emu::servePending(Task* me) {
    while (!me->pending.empty()) {
        Task::Call call = std::move(me->pending.front());
        me->pending.pop_front();
        call.fn();
        switchTo(call.caller);  // hand control back to the task that sent the message
    }
}

bool Emu::yieldTask() {
    if (tasks.size() < 2) return false;
    Task* me = current;
    auto it = std::find_if(tasks.begin(), tasks.end(), [&](const std::unique_ptr<Task>& p) { return p.get() == me; });
    size_t i = it == tasks.end() ? 0 : (size_t)(it - tasks.begin());
    for (size_t k = 1; k < tasks.size(); k++) {
        Task* t = tasks[(i + k) % tasks.size()].get();
        if (!t->finished) { switchTo(t); return true; }
    }
    return false;
}

uint32_t Emu::callInTask(Task* t, std::function<uint32_t()> fn) {
    Task* me = current;
    if (!t || t == me || t->finished) return fn();
    uint32_t result = 0;
    bool done = false;
    t->pending.push_back({me, [&] { result = fn(); done = true; }});
    while (!done && !t->finished) switchTo(t);
    return result;
}

Task* Emu::createTask(Module* m, const std::string& cmdTail, uint16_t show) {
    auto tp = std::make_unique<Task>();
    Task* t = tp.get();
    t->module = m;
    t->hTask = globalAlloc(0x40, 0x200);
    if (GlobalBlock* b = global(t->hTask)) b->owner = 0;
    t->dgroup = m->dgroup;
    t->scratchSel = globalAlloc(0x40, 0x10000);
    if (GlobalBlock* b = global(t->scratchSel)) b->owner = 0;
    t->scratchTop = 0x10000;
    t->curDrive = g_vfs.curDrive;
    t->curDir = g_vfs.curDir;
    m->usage++;

    // environment and program segment prefix (command tail at 80h)
    t->envSel = globalAlloc(0x40, 0x100);
    std::string env = std::string("PATH=C:\\WINDOWS;C:\\WINDOWS\\SYSTEM") + '\0' + "COMSPEC=C:\\COMMAND.COM" + '\0' +
                      "TEMP=C:\\WINDOWS\\TEMP" + '\0' + '\0' + "\x01" + '\0' + m->path + '\0';
    wrbuf(segptr(t->envSel, 0), env.data(), env.size());
    t->pspSel = globalAlloc(0x40, 0x100);
    uint8_t psp[0x100] = {0xcd, 0x20};
    psp[0x2c] = (uint8_t)t->envSel;
    psp[0x2d] = (uint8_t)(t->envSel >> 8);
    std::string tail = cmdTail.substr(0, 126);
    if (!tail.empty() && tail[0] != ' ') tail = " " + tail;
    psp[0x80] = (uint8_t)tail.size();
    memcpy(psp + 0x81, tail.data(), tail.size());
    psp[0x81 + tail.size()] = 0x0d;
    wrbuf(segptr(t->pspSel, 0), psp, sizeof psp);
    for (uint16_t sel : {t->envSel, t->pspSel})
        if (GlobalBlock* b = global(sel)) b->owner = t->hTask;

    // registers at the entry point
    const auto& d = m->image;
    auto rw16 = [&](size_t o) { return (uint16_t)(d[o] | (d[o + 1] << 8)); };
    uint32_t ne = rw16(0x3c) | ((uint32_t)rw16(0x3e) << 16);
    uint16_t sp = m->entrySp;
    if (!sp) sp = (uint16_t)std::min<uint32_t>(0xfffe, rw16(ne + rw16(ne + 0x22) + 8 * (m->autodata - 1) + 6) + m->stackSize + m->heapSize);
    sp &= ~1;
    CpuState& st = t->ctx;
    memset(st.r, 0, sizeof st.r);
    st.r[cpu::EBX] = m->stackSize;
    st.r[cpu::ECX] = m->heapSize;
    st.r[cpu::EDI] = t->dgroup;
    st.r[cpu::ESP] = sp;
    st.eip = m->entryIp;
    st.flags = 0x0202;
    auto seg = [&](int i, uint16_t sel) {
        const cpu::Desc* dd = mem->desc(sel);
        st.s[i].sel = sel;
        st.s[i].base = dd ? dd->base : 0;
        st.s[i].limit = dd ? dd->limit : 0;
    };
    seg(cpu::CS, m->segSel[m->entryCs]);
    seg(cpu::SS, t->dgroup);
    seg(cpu::DS, t->dgroup);
    seg(cpu::ES, t->pspSel);
    st.fpu.reset();
    showCmd = show;
    tasks.push_back(std::move(tp));

    if (tasks.size() > 1) {
        t->thread = std::thread([this, t] {
            {
                std::unique_lock<std::mutex> lk(taskMx);
                taskCv.wait(lk, [&] { return current == t; });
            }
            loadCpu(t->ctx);
            enterTask(t);
            servePending(t);
            cpu->run();
            if (!cpu->fault.empty()) logf("task %04X stopped: %s at %s", t->hTask, cpu->fault.c_str(), cpu->where().c_str());
            finishTask();
        });
    }
    logf("task %04X: %s", t->hTask, m->path.c_str());
    return t;
}

void Emu::finishTask() {
    Task* me = current;
    me->finished = true;
    logf("task %04X ended (%s)", me->hTask, me->module->name.c_str());
    if (onTaskExit) onTaskExit(me->hTask);
    // free the task's memory
    std::vector<uint16_t> owned;
    for (auto& kv : globals) if (kv.second.owner == me->hTask && !(kv.second.flags & 0x2000)) owned.push_back(kv.first);
    for (uint16_t h : owned) globalFree(h);
    me->module->usage--;
    if (me->module->usage <= 0) me->module->refCount = 0;
    // pass the processor to another task, or end the program
    Task* next = nullptr;
    for (auto& t : tasks) if (!t->finished) { next = t.get(); break; }
    std::unique_lock<std::mutex> lk(taskMx);
    if (!next) {
        quit = true;
        current = nullptr;
    } else {
        current = next;
    }
    taskCv.notify_all();
}

}  // namespace w16
