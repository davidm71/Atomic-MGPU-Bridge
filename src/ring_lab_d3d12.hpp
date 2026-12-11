#pragma once
#include <windows.h>
#include <d3d12.h>
#include "ring_lab_layout.hpp"
namespace mgpu { namespace ringlab {
inline D3D12_RESOURCE_DESC buffer_desc(UINT64 bytes) {
    D3D12_RESOURCE_DESC d{}; d.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width=bytes; d.Height=1; d.DepthOrArraySize=1; d.MipLevels=1;
    d.SampleDesc.Count=1; d.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR; return d;
}
inline HRESULT resource(ID3D12Device *dev, const D3D12_RESOURCE_DESC &d,
    D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES state, ID3D12Resource **out) {
    D3D12_HEAP_PROPERTIES p{}; p.Type=type; p.CreationNodeMask=1; p.VisibleNodeMask=1;
    return dev->CreateCommittedResource(&p,D3D12_HEAP_FLAG_NONE,&d,state,nullptr,IID_PPV_ARGS(out));
}
inline void texture_copy(ID3D12GraphicsCommandList *l, ID3D12Resource *buf,
    ID3D12Resource *tex, D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp, UINT64 offset, bool to_texture) {
    D3D12_TEXTURE_COPY_LOCATION b{}, t{};
    b.pResource=buf; b.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    b.PlacedFootprint=fp; b.PlacedFootprint.Offset=offset;
    t.pResource=tex; t.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    l->CopyTextureRegion(to_texture?&t:&b,0,0,0,to_texture?&b:&t,nullptr);
}
// Raw ownership intentionally matches RingRecheck's quarantine policy. Never call
// release() until all submitted work touching the query/readback has drained.
struct timestamps {
    ID3D12QueryHeap *heap=nullptr; ID3D12Resource *readback=nullptr; UINT64 freq=0;
    bool init(ID3D12Device *d, ID3D12CommandQueue *q) {
        D3D12_FEATURE_DATA_D3D12_OPTIONS3 opt{};
        if (FAILED(d->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS3,&opt,sizeof opt)) ||
            !opt.CopyQueueTimestampQueriesSupported || FAILED(q->GetTimestampFrequency(&freq)) || !freq) return false;
        D3D12_QUERY_HEAP_DESC h{}; h.Type=D3D12_QUERY_HEAP_TYPE_COPY_QUEUE_TIMESTAMP; h.Count=2;
        return SUCCEEDED(d->CreateQueryHeap(&h,IID_PPV_ARGS(&heap))) &&
            SUCCEEDED(resource(d,buffer_desc(16),D3D12_HEAP_TYPE_READBACK,D3D12_RESOURCE_STATE_COPY_DEST,&readback));
    }
    void begin(ID3D12GraphicsCommandList *l) { l->EndQuery(heap,D3D12_QUERY_TYPE_TIMESTAMP,0); }
    void end(ID3D12GraphicsCommandList *l) { l->EndQuery(heap,D3D12_QUERY_TYPE_TIMESTAMP,1);
        l->ResolveQueryData(heap,D3D12_QUERY_TYPE_TIMESTAMP,0,2,readback,0); }
    double elapsed(UINT64 *first=nullptr) {
        void *p=nullptr; D3D12_RANGE r{0,16};
        if (FAILED(readback->Map(0,&r,&p))) return -1;
        auto v=static_cast<const UINT64*>(p); if(first) *first=v[0]; double ms=milliseconds(v[0],v[1],freq);
        D3D12_RANGE w{0,0}; readback->Unmap(0,&w); return ms;
    }
    void release() { if(readback) readback->Release(); if(heap) heap->Release(); readback=nullptr; heap=nullptr; }
};
}}
