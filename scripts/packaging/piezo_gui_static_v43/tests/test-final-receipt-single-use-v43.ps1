[CmdletBinding()]
param([Parameter(Mandatory = $true)][string]$AuditRoot)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
if ($PSVersionTable.PSEdition -ne 'Desktop' -or $PSVersionTable.PSVersion.Major -ne 5 -or $PSVersionTable.PSVersion.Minor -ne 1) {
    throw 'This standalone final-receipt regression requires Windows PowerShell 5.1.'
}
$repoRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\..\..'))
$artifactRoot = [IO.Path]::Combine($repoRoot, 'artifacts').TrimEnd('\') + '\'
$AuditRoot = [IO.Path]::GetFullPath($AuditRoot)
if (-not $AuditRoot.StartsWith($artifactRoot, [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Regression artifacts must remain inside checkout artifacts.'
}
$cursor = [IO.DirectoryInfo]$AuditRoot
while ($null -ne $cursor) {
    if ($cursor.Exists -and (($cursor.Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0)) { throw 'Reparse output path refused.' }
    $cursor = $cursor.Parent
}
$caseRoot = Join-Path $AuditRoot ('final-receipt-single-use-' + [Guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($caseRoot)
$scriptNames = @('test-static-chain-v43.ps1', 'test-root-seal-boundary-v43.ps1',
    'test-finalize-integrity-candidate-v43.ps1', 'test-preflight-gates-v43.ps1',
    'test-static-gates-v43.ps1', 'test-source-scope-v43.ps1', 'test-negative-static-chain-v43.ps1')
foreach ($name in $scriptNames) {
    & {
        param($Name, $SourceRoot, $CaseRoot)
        $tokens = $null; $errors = $null
        $ast = [Management.Automation.Language.Parser]::ParseFile((Join-Path $SourceRoot $Name), [ref]$tokens, [ref]$errors)
        if ($errors.Count -ne 0) { throw "Script parse failed: $Name" }
        $functions = @($ast.FindAll({ param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -ceq 'Write-V43FinalReceiptNoOverwrite' }, $true))
        if ($functions.Count -ne 1) { throw "Expected one final receipt writer: $Name" }
        Invoke-Expression $functions[0].Extent.Text
        $path = Join-Path $CaseRoot ($Name + '.json')
        $json = '{"status":"SYNTHETIC","goPermitted":false}' + "`n"
        Write-V43FinalReceiptNoOverwrite $path $json
        $expected = (New-Object Text.UTF8Encoding($false)).GetBytes($json)
        if ([Convert]::ToBase64String([IO.File]::ReadAllBytes($path)) -cne [Convert]::ToBase64String($expected)) { throw 'Valid receipt bytes changed.' }
        $rejected = $false
        try { Write-V43FinalReceiptNoOverwrite $path $json } catch { $rejected = $true }
        if (-not $rejected -or [Convert]::ToBase64String([IO.File]::ReadAllBytes($path)) -cne [Convert]::ToBase64String($expected)) { throw 'Existing receipt was overwritten.' }

        $racePath = Join-Path $CaseRoot ($Name + '.race.json')
        $sentinel = 'COMPETING_RECEIPT_MUST_SURVIVE'
        function ConvertTo-Json {
            [CmdletBinding()]
            param([Parameter(ValueFromPipeline = $true)]$InputObject, [int]$Depth)
            process {
                [IO.File]::WriteAllText($racePath, $sentinel, (New-Object Text.UTF8Encoding($false)))
                Microsoft.PowerShell.Utility\ConvertTo-Json -InputObject $InputObject -Depth $Depth
            }
        }
        $rejected = $false
        try { Write-V43FinalReceiptNoOverwrite $racePath (([ordered]@{ status = 'SYNTHETIC' } | ConvertTo-Json -Depth 20) + "`n") } catch { $rejected = $true }
        if (-not $rejected -or [IO.File]::ReadAllText($racePath) -cne $sentinel) { throw 'Competing receipt was overwritten.' }
    } $name $PSScriptRoot $caseRoot
}
Write-Output "PASS_FINAL_RECEIPT_SINGLE_USE_V43 scripts=7 controls=21 goPermitted=false audit=$caseRoot"
