from pathlib import Path
from difflib import unified_diff

base = Path('OP2Framebuffer-upstream.cpp').read_text(encoding='utf-8')
anchor = '\tcase kOP2FBDebugCopyPanel: {'
assert base.count(anchor) == 1
assert 'case 97:' not in base
case = '''\tcase 97: { /* Sumire diagnostic: programmed MDP scanout state */
		if (args->scalarOutput == NULL || args->scalarOutputCount < 8) {
			return kIOReturnBadArgument;
		}
		IOLockLock(fFB->fLock);
		volatile uint32_t *pipe = fFB->fActivePipe;
		if (pipe == NULL) {
			IOLockUnlock(fFB->fLock);
			return kIOReturnNotReady;
		}
		const unsigned front = fFB->fFrontBuf;
		/* The CPU readback selector uses fPixels. Report a physical
		 * address only when the pointer matches a tracked buffer. */
		uint64_t readbackPhys = 0;
		if (front < 2 && fFB->fPixels == fFB->fBufPixels[front]) {
			readbackPhys = fFB->fBufPhys[front];
		} else if (fFB->fPixels == fFB->fBufPixels[0]) {
			readbackPhys = fFB->fBufPhys[0];
		} else if (fFB->fPixels == fFB->fBufPixels[1]) {
			readbackPhys = fFB->fBufPhys[1];
		}
		args->scalarOutput[0] = pipe[0x14 / 4];
		args->scalarOutput[1] = pipe[0x24 / 4];
		args->scalarOutput[2] = pipe[0x30 / 4];
		args->scalarOutput[3] = pipe[0x34 / 4];
		args->scalarOutput[4] = readbackPhys;
		args->scalarOutput[5] = fFB->fRowBytes;
		args->scalarOutput[6] = front;
		args->scalarOutput[7] = fFB->fCompletedSwapID;
		args->scalarOutputCount = 8;
		IOLockUnlock(fFB->fLock);
		return kIOReturnSuccess;
	}
'''
changed = base.replace(anchor, case + anchor, 1)
path = 'iokit/Kernel/arm/OP2Framebuffer.cpp'
patch = ''.join(unified_diff(base.splitlines(True), changed.splitlines(True),
                             fromfile='a/'+path, tofile='b/'+path))
assert patch.count('@@') == 2 and 'fActivePipe' in patch
Path('sumire-scanout-diagnostics.patch').write_bytes(patch.encode())
