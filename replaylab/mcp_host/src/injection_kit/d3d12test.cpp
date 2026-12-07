// d3d12test.cpp - minimal D3D12 app (swapchain + present loop) used to validate
// that injection happens BEFORE the D3D12 device is created.
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <stdio.h>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")

static const UINT kFrames = 4000;

int wmain()
{
    WNDCLASSW wc = {0};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"RDD3D12Test";
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(0, L"RDD3D12Test", L"RDD3D12Test", WS_OVERLAPPEDWINDOW, 120, 120,
                                640, 480, NULL, NULL, wc.hInstance, NULL);
    ShowWindow(hwnd, SW_SHOW);

    IDXGIFactory4 *factory = NULL;
    CreateDXGIFactory1(__uuidof(IDXGIFactory4), (void **)&factory);
    if (!factory)
    {
        wprintf(L"factory failed\n");
        return 1;
    }

    ID3D12Device *dev = NULL;
    if (FAILED(D3D12CreateDevice(NULL, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), (void **)&dev)))
    {
        wprintf(L"D3D12CreateDevice failed\n");
        return 1;
    }

    ID3D12CommandQueue *queue = NULL;
    D3D12_COMMAND_QUEUE_DESC qd = {};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    dev->CreateCommandQueue(&qd, __uuidof(ID3D12CommandQueue), (void **)&queue);

    DXGI_SWAP_CHAIN_DESC1 scd = {};
    scd.Width = 640;
    scd.Height = 480;
    scd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.SampleDesc.Count = 1;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 2;
    scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

    IDXGISwapChain1 *sc1 = NULL;
    factory->CreateSwapChainForHwnd(queue, hwnd, &scd, NULL, NULL, &sc1);
    IDXGISwapChain3 *swap = NULL;
    if (sc1)
        sc1->QueryInterface(__uuidof(IDXGISwapChain3), (void **)&swap);

    ID3D12DescriptorHeap *heap = NULL;
    D3D12_DESCRIPTOR_HEAP_DESC hd = {};
    hd.NumDescriptors = 2;
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    dev->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap), (void **)&heap);
    UINT rtvSize = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    ID3D12Resource *rt[2] = {NULL, NULL};
    D3D12_CPU_DESCRIPTOR_HANDLE h0 = heap->GetCPUDescriptorHandleForHeapStart();
    for (UINT i = 0; i < 2; i++)
    {
        swap->GetBuffer(i, __uuidof(ID3D12Resource), (void **)&rt[i]);
        D3D12_CPU_DESCRIPTOR_HANDLE h = h0;
        h.ptr += i * rtvSize;
        dev->CreateRenderTargetView(rt[i], NULL, h);
    }

    ID3D12CommandAllocator *alloc = NULL;
    dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator),
                                (void **)&alloc);
    ID3D12GraphicsCommandList *list = NULL;
    dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, NULL,
                           __uuidof(ID3D12GraphicsCommandList), (void **)&list);
    list->Close();

    ID3D12Fence *fence = NULL;
    dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), (void **)&fence);
    HANDLE ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    UINT64 fenceVal = 0;

    wprintf(L"pid=%lu d3d12 device ok\n", GetCurrentProcessId());
    fflush(stdout);

    for (UINT frame = 0; frame < kFrames; frame++)
    {
        alloc->Reset();
        list->Reset(alloc, NULL);
        D3D12_RESOURCE_BARRIER b = {};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = rt[swap->GetCurrentBackBufferIndex()];
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        list->ResourceBarrier(1, &b);

        D3D12_CPU_DESCRIPTOR_HANDLE h = h0;
        h.ptr += swap->GetCurrentBackBufferIndex() * rtvSize;
        const float clear[4] = {0.15f, 0.25f, 0.35f, 1.0f};
        list->ClearRenderTargetView(h, clear, 0, NULL);

        D3D12_RESOURCE_BARRIER b2 = b;
        b2.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        b2.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        list->ResourceBarrier(1, &b2);
        list->Close();

        ID3D12CommandList *lists[] = {list};
        queue->ExecuteCommandLists(1, lists);
        swap->Present(1, 0);

        queue->Signal(fence, ++fenceVal);
        if (fence->GetCompletedValue() < fenceVal)
        {
            fence->SetEventOnCompletion(fenceVal, ev);
            WaitForSingleObject(ev, 1000);
        }

        MSG msg;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Sleep(8);
    }

    wprintf(L"done\n");
    return 0;
}
