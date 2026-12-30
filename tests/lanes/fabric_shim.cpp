#include "fabric_shim.hpp"

#include <rdma/fabric.h>
#include <rdma/fi_cm.h>
#include <rdma/fi_domain.h>
#include <rdma/fi_endpoint.h>
#include <rdma/fi_eq.h>
#include <rdma/fi_errno.h>

#include <dlfcn.h>

#include <cstring>
#include <deque>

namespace
{
template <typename F>
F real(char const* name)
{
    return reinterpret_cast<F>(::dlsym(RTLD_NEXT, name));
}

// Puts a changed copy of an object's function table in place. The tcp provider has one static table per kind of object,
// so one copy and one original of each are enough.
template <typename Ops, typename Change>
void replace(Ops*& ops, Ops& copy, Ops& original, Change change)
{
    static bool const first = [&] {
        original = *ops;
        copy = *ops;
        change(copy);
        return true;
    }();
    (void)first;
    ops = &copy;
}

fi_ops_fabric fabricOps, realFabricOps;
fi_ops_domain domainOps, realDomainOps;
fi_ops_mr mrOps, realMrOps;
fi_ops regionOps, realRegionOps;
fi_ops_msg msgOps, realMsgOps;
fi_ops_cq cqOps, realCqOps;

ssize_t recv(fid_ep*, void*, size_t, void*, fi_addr_t, void*)
{
    if (shim::refuse > 0)
    {
        --shim::refuse;
        ++shim::refused;
        return -FI_EAGAIN;
    }
    ++shim::posted; // not handed on: a write with immediate data takes no receive on tcp
    return 0;
}

std::atomic<fid_cq*> targetQueue{nullptr}; // the queue that last gave a write with immediate data
// While shim::hold is set. The tcp provider only takes in data when the queue is read, a NIC does it by itself. Used by
// one connection of one test thread at a time.
std::deque<fi_cq_data_entry> held;

ssize_t cqRead(fid_cq* cq, void* buf, size_t count)
{
    if (cq == targetQueue && shim::failRead)
    {
        return -FI_EAVAIL;
    }
    if (cq == targetQueue && !shim::hold && !held.empty())
    {
        *static_cast<fi_cq_data_entry*>(buf) = held.front();
        held.pop_front();
        --shim::waiting;
        if (shim::onRead)
        {
            shim::onRead();
        }
        ++shim::written;
        return 1;
    }
    auto const result = realCqOps.read(cq, buf, count);
    if (result == 1 && (static_cast<fi_cq_data_entry*>(buf)->flags & FI_REMOTE_CQ_DATA) != 0)
    {
        targetQueue = cq;
        if (shim::hold)
        {
            held.push_back(*static_cast<fi_cq_data_entry*>(buf));
            ++shim::waiting;
            return -FI_EAGAIN;
        }
        ++shim::written;
    }
    return result;
}

ssize_t cqReadErr(fid_cq* cq, fi_cq_err_entry* entry, uint64_t flags)
{
    if (cq == targetQueue && shim::failRead.exchange(false))
    {
        std::memset(entry, 0, sizeof(*entry));
        entry->flags = FI_RECV;
        entry->err = FI_EIO;
        return 1;
    }
    return realCqOps.readerr(cq, entry, flags);
}

int closeRegion(fid* region)
{
    --shim::regions;
    return realRegionOps.close(region);
}

int regattr(fid* domain, fi_mr_attr const* attr, uint64_t flags, fid_mr** mr)
{
    if (shim::noMemory)
    {
        return -FI_ENOMEM;
    }
    auto const result = realMrOps.regattr(domain, attr, flags, mr);
    if (result == 0)
    {
        ++shim::regions;
        replace((*mr)->fid.ops, regionOps, realRegionOps, [](fi_ops& ops) { ops.close = closeRegion; });
    }
    return result;
}

int endpoint(fid_domain* domain, fi_info* info, fid_ep** ep, void* context)
{
    auto const result = realDomainOps.endpoint(domain, info, ep, context);
    if (result == 0)
    {
        replace((*ep)->msg, msgOps, realMsgOps, [](fi_ops_msg& ops) { ops.recv = recv; });
    }
    return result;
}

int cqOpen(fid_domain* domain, fi_cq_attr* attr, fid_cq** cq, void* context)
{
    auto const result = realDomainOps.cq_open(domain, attr, cq, context);
    if (result == 0)
    {
        replace((*cq)->ops, cqOps, realCqOps, [](fi_ops_cq& ops) {
            ops.read = cqRead;
            ops.readerr = cqReadErr;
        });
    }
    return result;
}

int openDomain(fid_fabric* fabric, fi_info* info, fid_domain** domain, void* context)
{
    auto const result = realFabricOps.domain(fabric, info, domain, context);
    if (result == 0)
    {
        replace((*domain)->ops, domainOps, realDomainOps, [](fi_ops_domain& ops) {
            ops.endpoint = endpoint;
            ops.cq_open = cqOpen;
        });
        replace((*domain)->mr, mrOps, realMrOps, [](fi_ops_mr& ops) { ops.regattr = regattr; });
    }
    return result;
}
} // namespace

// The binary exports both (CMakeLists.txt), so MXL's calls come here first.
extern "C" {
int fi_getinfo(uint32_t version, char const* node, char const* service, uint64_t flags, fi_info const* hints, fi_info** info)
{
    static auto const next = real<decltype(&fi_getinfo)>("fi_getinfo");
    auto const result = next(version, node, service, flags, hints, info);
    for (auto* it = result == 0 && shim::needReceives ? *info : nullptr; it != nullptr; it = it->next)
    {
        it->rx_attr->mode |= FI_RX_CQ_DATA;
    }
    return result;
}

int fi_fabric2(fi_info* info, fid_fabric** fabric, uint64_t flags, void* context)
{
    static auto const next = real<decltype(&fi_fabric2)>("fi_fabric2");
    auto const result = next(info, fabric, flags, context);
    if (result == 0 && std::strcmp(info->fabric_attr->prov_name, "tcp") == 0)
    {
        replace((*fabric)->ops, fabricOps, realFabricOps, [](fi_ops_fabric& ops) { ops.domain = openDomain; });
    }
    return result;
}
}
