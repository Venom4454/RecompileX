#!/usr/bin/env python3
import sys
from pathlib import Path

from localize_mesh_outputs import apply

DEVICE = "MoltenVK/MoltenVK/GPUObjects/MVKDevice.h"
DEVICE_SOURCE = "MoltenVK/MoltenVK/GPUObjects/MVKDevice.mm"
QUEUE = "MoltenVK/MoltenVK/GPUObjects/MVKQueue.mm"
ENCODER = "MoltenVK/MoltenVK/Commands/MVKCommandBuffer.h"
ENCODER_SOURCE = "MoltenVK/MoltenVK/Commands/MVKCommandBuffer.mm"
BARRIER = "MoltenVK/MoltenVK/Commands/MVKCmdPipeline.mm"

EDITS = {
    DEVICE: (
        ("""	void addResidencySet(id<MTLCommandQueue> queue) {
""", """	void commitCommandBuffer(id<MTLCommandBuffer> mtlCmdBuff) {
#if MVK_XCODE_16
		@synchronized(_residencySet) {
			[mtlCmdBuff commit];
		}
#else
		[mtlCmdBuff commit];
#endif
	}

	id<MTLBuffer> getOrderMTLBuffer() { return _orderMTLBuffer; }

	void addResidencySet(id<MTLCommandQueue> queue) {
"""),
        ("""	id<MTLFence> _barrierFences[kMVKBarrierStageCount][kMVKBarrierFenceCount];
""", """	id<MTLFence> _barrierFences[kMVKBarrierStageCount][kMVKBarrierFenceCount];
	id<MTLBuffer> _orderMTLBuffer = nil;
"""),
    ),
    DEVICE_SOURCE: (
        ("""#include <sys/stat.h>
""", """#include <sys/stat.h>
#include <cstdlib>
"""),
        ("""	// Initialize fences for execution barriers
""", """	if (hasResidencySet() && !getenv("RX_LIST_GPU_BUFFERS")) {
		_orderMTLBuffer = [_physicalDevice->getMTLDevice() newBufferWithLength: 16 options: MTLResourceStorageModePrivate];
		if (_orderMTLBuffer) { makeResident(_orderMTLBuffer); }
	}

	// Initialize fences for execution barriers
"""),
        ("""	for (auto &fences: _barrierFences) for (auto fence: fences) [fence release];
""", """	for (auto &fences: _barrierFences) for (auto fence: fences) [fence release];
	[_orderMTLBuffer release];
"""),
        ("""void MVKDevice::encodeGPUAddressableBuffers(MVKUseResourceHelper& resources, MVKResourceUsageStages stage) {
""", """void MVKDevice::encodeGPUAddressableBuffers(MVKUseResourceHelper& resources, MVKResourceUsageStages stage) {
	if (_orderMTLBuffer) {
		resources.add(_orderMTLBuffer, stage, true);
		return;
	}
"""),
    ),
    QUEUE: (
        ("""		[mtlCmdBuff commit];
		[mtlCmdBuff waitUntilCompleted];
""", """		_device->commitCommandBuffer(mtlCmdBuff);
		[mtlCmdBuff waitUntilCompleted];
"""),
        ("""	[mtlCmdBuff commit];
	[mtlCmdBuff release];		// retained
""", """	_device->commitCommandBuffer(mtlCmdBuff);
	[mtlCmdBuff release];		// retained
"""),
        ("""		[mtlCmdBuff addCompletedHandler: ^(id<MTLCommandBuffer> mtlCB) { this->finish(); }];
		[mtlCmdBuff commit];
""", """		[mtlCmdBuff addCompletedHandler: ^(id<MTLCommandBuffer> mtlCB) { this->finish(); }];
		_device->commitCommandBuffer(mtlCmdBuff);
"""),
    ),
    ENCODER: (
        ("""	void setBarrier(uint64_t sourceStageMask, uint64_t destStageMask);
""", """	void setBarrier(uint64_t sourceStageMask, uint64_t destStageMask);
	bool keepsComputeEncoding(uint64_t sourceStageMask, uint64_t destStageMask);
	void deferBarrier(uint64_t sourceStageMask, uint64_t destStageMask);
"""),
        ("""	uint32_t _mtlComputeEncoderStages;
""", """	uint32_t _mtlComputeEncoderStages;
	MVKSmallVector<std::pair<uint64_t, uint64_t>, 8> _deferredBarriers;
	MVKBarrierStage _computeEncodingStage = kMVKBarrierStageNone;
	bool _computeBarrierPending = false;
"""),
    ),
    ENCODER_SOURCE: (
        ("""	// Synchronize all stages to their fences at index 0, which will be waited on in the next command buffer.
	for (int i = 0; i < kMVKBarrierStageCount; ++i) {
		auto fenceIndex = fenceSlots.update[i];
		if (!fenceIndex) continue;

		auto encoder = [mtlCommandBuffer blitCommandEncoder];
		[encoder waitForFence:device->getFence((MVKBarrierStage)i, fenceIndex)];
		[encoder updateFence:device->getFence((MVKBarrierStage)i, 0)];
		[encoder endEncoding];
	}
""", """	id<MTLBuffer> order = device->getOrderMTLBuffer();
	if (order) {
		id<MTLBlitCommandEncoder> encoder = nil;
		for (int i = 0; i < kMVKBarrierStageCount; ++i) {
			auto fenceIndex = fenceSlots.update[i];
			if (!fenceIndex) continue;
			if (!encoder) { encoder = [mtlCommandBuffer blitCommandEncoder]; }
			[encoder waitForFence:device->getFence((MVKBarrierStage)i, fenceIndex)];
		}
		if (!encoder) return;
		[encoder fillBuffer: order range: NSMakeRange(0, 4) value: 0];
		for (int i = 0; i < kMVKBarrierStageCount; ++i) {
			if (fenceSlots.update[i]) { [encoder updateFence:device->getFence((MVKBarrierStage)i, 0)]; }
		}
		[encoder endEncoding];
		return;
	}

	// Synchronize all stages to their fences at index 0, which will be waited on in the next command buffer.
	for (int i = 0; i < kMVKBarrierStageCount; ++i) {
		auto fenceIndex = fenceSlots.update[i];
		if (!fenceIndex) continue;

		auto encoder = [mtlCommandBuffer blitCommandEncoder];
		[encoder waitForFence:device->getFence((MVKBarrierStage)i, fenceIndex)];
		[encoder updateFence:device->getFence((MVKBarrierStage)i, 0)];
		[encoder endEncoding];
	}
"""),
        ("""

void MVKCommandEncoder::encodeBarrierWaits(MVKCommandUse use) {
""", """
bool MVKCommandEncoder::keepsComputeEncoding(uint64_t sourceStageMask, uint64_t destStageMask) {
	if (!_mtlComputeEncoder || _computeEncodingStage == kMVKBarrierStageNone) return false;
	if (!_device->getOrderMTLBuffer() || !_timestampStageCounterQueries.empty()) return false;
	if (!mvkIsAnyFlagEnabled(destStageMask, ~(1ull << kMVKBarrierStageFragment))) return true;
	auto &fenceSlots = _pEncodingContext->fenceSlots;
	for (int i = 0; i < kMVKBarrierStageCount; ++i) {
		if (!mvkIsAnyFlagEnabled(sourceStageMask, 1ull << i)) continue;
		if (fenceSlots.wait[_computeEncodingStage][i] != fenceSlots.update[i]) return false;
	}
	return true;
}

void MVKCommandEncoder::deferBarrier(uint64_t sourceStageMask, uint64_t destStageMask) {
	_deferredBarriers.emplace_back(sourceStageMask, destStageMask);
	_computeBarrierPending = true;
}

void MVKCommandEncoder::encodeBarrierWaits(MVKCommandUse use) {
"""),
        ("""	endMetalEncoding(_mtlBlitEncoder);
    _mtlBlitEncoderUse = kMVKCommandUseNone;
""", """	endMetalEncoding(_mtlBlitEncoder);
    _mtlBlitEncoderUse = kMVKCommandUseNone;

	for (auto& barrier : _deferredBarriers) { setBarrier(barrier.first, barrier.second); }
	_deferredBarriers.clear();
	_computeBarrierPending = false;
"""),
        ("""		_mtlComputeEncoder = [_mtlCmdBuffer computeCommandEncoderWithDispatchType:getDispatchType(cmdUse)];
		retainIfImmediatelyEncoding(_mtlComputeEncoder);
		beginMetalComputeEncoding(cmdUse);
	}
""", """		_mtlComputeEncoder = [_mtlCmdBuffer computeCommandEncoderWithDispatchType:getDispatchType(cmdUse)];
		retainIfImmediatelyEncoding(_mtlComputeEncoder);
		beginMetalComputeEncoding(cmdUse);
		_computeEncodingStage = commandUseToBarrierStage(cmdUse);
		if (id<MTLBuffer> order = _device->getOrderMTLBuffer()) {
			[_mtlComputeEncoder useResource: order usage: MTLResourceUsageRead | MTLResourceUsageWrite];
		}
	} else if (_computeBarrierPending) {
		_computeBarrierPending = false;
		[_mtlComputeEncoder memoryBarrierWithScope: MTLBarrierScopeBuffers | MTLBarrierScopeTextures];
	}
"""),
        ("""		_mtlBlitEncoder = [_mtlCmdBuffer blitCommandEncoder];
		retainIfImmediatelyEncoding(_mtlBlitEncoder);
	}
""", """		_mtlBlitEncoder = [_mtlCmdBuffer blitCommandEncoder];
		retainIfImmediatelyEncoding(_mtlBlitEncoder);
	}
	const bool ordersBlit = needWaits && _device->getOrderMTLBuffer();
"""),
        ("""	if (needWaits) {
		encodeBarrierWaits(cmdUse);
	}
	return _mtlBlitEncoder;
""", """	if (needWaits) {
		encodeBarrierWaits(cmdUse);
	}
	if (ordersBlit) { [_mtlBlitEncoder fillBuffer: _device->getOrderMTLBuffer() range: NSMakeRange(0, 4) value: 0]; }
	return _mtlBlitEncoder;
"""),
    ),
    BARRIER: (
        ("""		cmdEncoder->endCurrentMetalEncoding();

		for (auto& b : _barriers) {
			uint64_t sourceStageMask = mvkBarrierStagesFromPipelineStageFlags(b.srcStageMask), destStageMask = mvkBarrierStagesFromPipelineStageFlags(b.dstStageMask);
			cmdEncoder->setBarrier(sourceStageMask, destStageMask);
		}
""", """		bool kept = !_barriers.empty();
		for (auto& b : _barriers) {
			kept = kept && cmdEncoder->keepsComputeEncoding(mvkBarrierStagesFromPipelineStageFlags(b.srcStageMask), mvkBarrierStagesFromPipelineStageFlags(b.dstStageMask));
		}
		if (!kept) { cmdEncoder->endCurrentMetalEncoding(); }

		for (auto& b : _barriers) {
			uint64_t sourceStageMask = mvkBarrierStagesFromPipelineStageFlags(b.srcStageMask), destStageMask = mvkBarrierStagesFromPipelineStageFlags(b.dstStageMask);
			if (kept) { cmdEncoder->deferBarrier(sourceStageMask, destStageMask); }
			else { cmdEncoder->setBarrier(sourceStageMask, destStageMask); }
		}
"""),
    ),
}


def main(arguments):
    if len(arguments) != 1:
        print("usage: order_passes.py <MoltenVK directory>", file=sys.stderr)
        return 2
    root = Path(arguments[0])
    try:
        changed = {root / name: apply((root / name).read_text(encoding="utf-8"), edits, name) for name, edits in EDITS.items()}
    except (OSError, ValueError) as error:
        print(error, file=sys.stderr)
        return 1
    for path, text in changed.items():
        path.write_text(text, encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
