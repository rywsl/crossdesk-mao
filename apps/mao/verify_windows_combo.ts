// SPDX-License-Identifier: GPL-3.0-only
// Exercise Bun's actual release ABI without opening a desktop or granting input.
import { CString, dlopen, FFIType as t } from "bun:ffi";
import { strict as assert } from "node:assert";
import { createHash } from "node:crypto";
import { resolve } from "node:path";

const [binary, manifest] = Bun.argv.slice(2);
assert(binary && manifest, "Usage: bun verify_windows_combo.ts <dll> <mcu-runtime.json>");
const receipt = await Bun.file(manifest).json();
assert.equal(receipt.schema, "mao.mcu.runtime/1");
assert.equal(receipt.platform, "windows");
assert.equal(receipt.arch, process.arch);
assert.equal(receipt.sourcePolicy, "closed-binary-only");
const library = dlopen(resolve(binary), {
  mao_computer_use_runtime_create: { args: [t.ptr], returns: t.ptr },
  mao_computer_use_runtime_request: { args: [t.ptr, t.ptr], returns: t.ptr },
  mao_computer_use_runtime_free_response: { args: [t.ptr], returns: t.void },
  mao_computer_use_runtime_destroy: { args: [t.ptr], returns: t.void },
  mcu_combo_v621_resource_info: { args: [t.u32, t.ptr, t.u64], returns: t.u64 },
  mcu_combo_v621_resource_bytes: { args: [t.u32, t.u64, t.ptr, t.u64], returns: t.u64 },
});
const api = library.symbols;
const json = (value: object) => Buffer.from(JSON.stringify(value) + "\0");
const digest = (value: string) => value.replace(/^sha256:/i, "").toLowerCase();

function runtimeInfo() {
  const handle = api.mao_computer_use_runtime_create(json({
    protocol: "mao.crossdesk.local/1", session: "smoke-session-0123456789abcd",
    target: "display-capability", targetScope: "display",
  }));
  assert(handle, "Unable to create a runtime handle");
  try {
    const response = api.mao_computer_use_runtime_request(handle, json({ op: "runtime_info" }));
    assert(response, "Missing runtime_info response");
    try {
      return JSON.parse(new CString(response).toString());
    } finally {
      api.mao_computer_use_runtime_free_response(response);
    }
  } finally {
    api.mao_computer_use_runtime_destroy(handle);
  }
}

try {
  const info = runtimeInfo();
  assert(info.ok && info.mcuLinked, "Missing the linked MCU runtime");
  assert.equal(info.mcuAbi, 1);
  assert.equal(info.resourceCount, 7);
  assert(info.resourceManifest.includes("V1.4/int8/candidate"));
  const policy = JSON.parse(info.providerManifest);
  assert.deepEqual(policy.compiledProviders, receipt.providers, "Execution provider order mismatch");
  const names = new Set<string>();
  const buffer = Buffer.alloc(1024 * 1024);
  let total = 0;
  for (let i = 0; i < info.resourceCount; i++) {
    const size = Number(api.mcu_combo_v621_resource_info(i, buffer, BigInt(buffer.length)));
    assert(size > 0 && size <= buffer.length, "Invalid resource descriptor");
    const entry = JSON.parse(buffer.toString("utf8", 0, size));
    assert(typeof entry.name === "string" && entry.name && !names.has(entry.name));
    names.add(entry.name);
    const length = Number(api.mcu_combo_v621_resource_bytes(i, 0n, null, 0n));
    assert(Number.isSafeInteger(length) && length > 0 && length === entry.size);
    const hash = createHash("sha256");
    for (let offset = 0; offset < length;) {
      const count = Number(api.mcu_combo_v621_resource_bytes(i, BigInt(offset), buffer, BigInt(buffer.length)));
      assert(count > 0 && count <= buffer.length && count <= length - offset);
      hash.update(buffer.subarray(0, count));
      offset += count;
    }
    const actual = hash.digest("hex");
    assert.equal(actual, digest(entry.sha256), "Embedded resource checksum mismatch");
    if (entry.name === "vision_v6.onnx") assert.equal(actual, digest(receipt.modelSha256));
    total += length;
  }
  assert(names.has("vision_v6.onnx"), "Missing the INT8 model");
  console.log("Verified embedded resources", names.size, total, policy.compiledProviders);
} finally {
  library.close();
}
