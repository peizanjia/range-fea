# Pure receipt validation only: no compilation, native calls, child processes or product actions.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
if ($PSVersionTable.PSEdition -ne 'Desktop' -or $PSVersionTable.PSVersion.Major -ne 5 -or $PSVersionTable.PSVersion.Minor -ne 1) {
    throw 'Worker receipt type regression requires Windows PowerShell 5.1.'
}
. (Join-Path $PSScriptRoot '..\runtime\contract-common-v43.ps1')

$manifestSha = 'a' * 64
$identitySha = 'b' * 64
$token = 'c' * 32
$workerPid = 731
$supervisorPid = 732
$ready = [ordered]@{
    schema = 'range.pc11-v43-worker-handshake/v1'; candidateVersion = 'v43'
    issuedBy = 'supervisor-contract-v43'; candidateManifestSha256 = $manifestSha
    candidateManifestIdentitySha256 = $identitySha; token = $token
    workerPid = $workerPid; supervisorPid = $supervisorPid; goPermitted = $false
    productActions = [ordered]@{ guiLaunched = $false; savePerformed = $false; runPerformed = $false; confirmPerformed = $false }
} | ConvertTo-Json -Depth 10 | ConvertFrom-Json
$terminal = [ordered]@{
    schema = 'range.pc11-v43-worker-terminal/v1'; status = 'FIXTURE_COMPLETE'
    candidateVersion = 'v43'; variant = 'OFF'; staticOnly = $true; fixtureOnly = $true
    candidateManifestSha256 = $manifestSha; candidateManifestIdentitySha256 = $identitySha
    supervisorToken = $token; workerPid = $workerPid; supervisorPid = $supervisorPid; goPermitted = $false
    productActions = [ordered]@{ guiLaunched = $false; savePerformed = $false; runPerformed = $false; confirmPerformed = $false }
} | ConvertTo-Json -Depth 10 | ConvertFrom-Json

$cases = 0
foreach ($kind in @('handshake', 'terminal')) {
    $template = if ($kind -ceq 'handshake') { $ready } else { $terminal }
    $validator = if ($kind -ceq 'handshake') { 'Assert-V43WorkerHandshake' } else { 'Assert-V43WorkerTerminal' }
    & $validator $template $manifestSha $identitySha $token $workerPid $supervisorPid
    $cases++
    $mutations = New-Object 'System.Collections.Generic.List[object]'
    $stringFields = if ($kind -ceq 'handshake') {
        @('schema', 'candidateVersion', 'issuedBy', 'candidateManifestSha256', 'candidateManifestIdentitySha256', 'token')
    } else {
        @('schema', 'status', 'candidateVersion', 'variant', 'candidateManifestSha256', 'candidateManifestIdentitySha256', 'supervisorToken')
    }
    foreach ($field in $stringFields) {
        foreach ($bad in @(
            [pscustomobject]@{ label = 'empty-array'; value = @() },
            [pscustomobject]@{ label = 'repeated-array'; value = @($template.$field, $template.$field) },
            [pscustomobject]@{ label = 'mismatched-string'; value = 'wrong' },
            [pscustomobject]@{ label = 'null'; value = $null }
        )) {
            $mutations.Add([pscustomobject]@{ field = $field; label = $bad.label; value = $bad.value })
        }
    }
    $booleanFields = if ($kind -ceq 'handshake') { @('goPermitted') } else { @('goPermitted', 'fixtureOnly', 'staticOnly') }
    foreach ($field in $booleanFields) {
        foreach ($bad in @(
            [pscustomobject]@{ label = 'number'; value = [int]$template.$field },
            [pscustomobject]@{ label = 'string'; value = [string]$template.$field },
            [pscustomobject]@{ label = 'empty-array'; value = @() },
            [pscustomobject]@{ label = 'repeated-array'; value = @($template.$field, $template.$field) },
            [pscustomobject]@{ label = 'opposite'; value = -not $template.$field }
        )) {
            $mutations.Add([pscustomobject]@{ field = $field; label = $bad.label; value = $bad.value })
        }
    }
    foreach ($field in @('workerPid', 'supervisorPid')) {
        foreach ($bad in @(
            [pscustomobject]@{ label = 'string'; value = [string]$template.$field },
            [pscustomobject]@{ label = 'fraction'; value = $template.$field + 0.1 },
            [pscustomobject]@{ label = 'mismatch'; value = $template.$field + 1 },
            [pscustomobject]@{ label = 'array'; value = @($template.$field) }
        )) {
            $mutations.Add([pscustomobject]@{ field = $field; label = $bad.label; value = $bad.value })
        }
    }
    foreach ($mutation in $mutations) {
        $mutant = $template | ConvertTo-Json -Depth 10 | ConvertFrom-Json
        $mutant.($mutation.field) = $mutation.value
        # Test the JSON shapes actually consumed by the worker and supervisor.
        $mutant = $mutant | ConvertTo-Json -Depth 10 | ConvertFrom-Json
        $rejected = $false
        try { & $validator $mutant $manifestSha $identitySha $token $workerPid $supervisorPid }
        catch { $rejected = $true }
        if (-not $rejected) { throw "$kind accepted $($mutation.field)/$($mutation.label)." }
        $cases++
    }
    foreach ($field in @('guiLaunched', 'savePerformed', 'runPerformed', 'confirmPerformed')) {
        foreach ($bad in @(0, 'False', $true, @())) {
            $mutant = $template | ConvertTo-Json -Depth 10 | ConvertFrom-Json
            $mutant.productActions.$field = $bad
            $rejected = $false
            try { & $validator $mutant $manifestSha $identitySha $token $workerPid $supervisorPid }
            catch { $rejected = $true }
            if (-not $rejected) { throw "$kind accepted mistyped or enabled action $field." }
            $cases++
        }
    }
    foreach ($shape in @('missing-action', 'extra-action')) {
        $mutant = $template | ConvertTo-Json -Depth 10 | ConvertFrom-Json
        if ($shape -ceq 'missing-action') { $mutant.productActions.PSObject.Properties.Remove('guiLaunched') }
        else { $mutant.productActions | Add-Member -NotePropertyName unexpected -NotePropertyValue $false }
        $rejected = $false
        try { & $validator $mutant $manifestSha $identitySha $token $workerPid $supervisorPid }
        catch { $rejected = $true }
        if (-not $rejected) { throw "$kind accepted $shape." }
        $cases++
    }
}
Write-Output "PASS worker receipt scalar types: $cases cases; synthetic only; no GO or product readiness claim."
