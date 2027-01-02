// Part of layer_call_chain.cpp: the last read of its hold-panel tests (kPanelLeaving).

// A release beside a repeat is not ordered on the GPU before that repeat: its
// copy is only on its way, and the software adapter of a busy machine may take
// longer for it than the 30 ms. So the same image is read again for 30 ms more.
// An image the bridge left uncopied stays wrong however often it is read.
void settle_leaving_read(const HoldPanelRead& read) {
    ComPtr<ID3D12Fence> fence;
    if (FAILED(g_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(fence.GetAddressOf())))) {
        return;
    }
    ID3D12CommandList* const lists[] = {read.list.Get()};
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(30);
    for (std::uint64_t attempt = 1;; ++attempt) {
        g_runtime_queue->ExecuteCommandLists(1, lists);
        if (FAILED(g_runtime_queue->Signal(fence.Get(), attempt))) {
            return;
        }
        // To its end: a command list still running may not be run again.
        while (fence->GetCompletedValue() < attempt) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        void* mapped = nullptr;
        const D3D12_RANGE range{0, 1};
        if (FAILED(read.readback->Map(0, &range, &mapped))) {
            return;
        }
        const bool right = *static_cast<const std::uint8_t*>(mapped) == read.expected;
        const D3D12_RANGE none{0, 0};
        read.readback->Unmap(0, &none);
        if (right) {
            g_hold_panel_late.fetch_add(attempt > 1 ? 1U : 0U);
            return;
        }
        if (std::chrono::steady_clock::now() >= until) {
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}
