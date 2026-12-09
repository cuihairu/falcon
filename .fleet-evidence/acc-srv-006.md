# ACC-SRV-006 evidence

## Unit / integration (wsbuild Release, /tmp/acc006/wsbuild)
- JsonRpcStrongIdentity|AccountDeviceStore|AccountGate|DeviceAttestationProduction|DeviceClaim|Attestation: 21/21 passed
- ConfigTest|DeviceRegistryService: 53/53 passed

## Real-binary e2e (falcon-accountd + falcon-daemon, throwaway /tmp/acc006/e2e)
See acc-srv-006-e2e-run.log. Accountd lookup via POST /api/v1/devices/lookup with service token.
- STEP 0 (no device): all -32002
- STEP 1: account bind via API; addUri before ledger entry -32002; accountBind ok; accountDevices ok
- STEP 2: operator grant nas_task_manage; addUri passes gate (engine -32603 stub protocol); listDir w/o browse grant -32002; replay second use -32002; self-reported / forged / no header -32002
- STEP 3: restart with fresh daemon home (ledger from disk, no grant) -> accountDevices ok, addUri -32002
- STEP 4: accountd unbind via API -> addUri / accountDevices / accountBind all -32002

## Scope
NAS-014 panel visibility is out of scope. e2e scripts are throwaway (/tmp), not committed.
