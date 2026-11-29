[CmdletBinding()]
param([Parameter(Mandatory = $true)][string]$AuditRoot)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
if ($PSVersionTable.PSEdition -ne 'Desktop' -or $PSVersionTable.PSVersion.Major -ne 5 -or $PSVersionTable.PSVersion.Minor -ne 1) {
    throw 'This standalone producer single-use regression requires Windows PowerShell 5.1.'
}
$repoRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\..\..'))
$AuditRoot = [IO.Path]::GetFullPath($AuditRoot)
if (-not $AuditRoot.StartsWith($repoRoot.TrimEnd('\') + '\', [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Regression artifacts must remain inside the checkout.'
}
$cursor = [IO.DirectoryInfo]$AuditRoot
while ($null -ne $cursor) {
    if ($cursor.Exists -and (($cursor.Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0)) { throw 'Reparse regression output path refused.' }
    $cursor = $cursor.Parent
}
$caseRoot = Join-Path $AuditRoot ('producer-single-use-' + [Guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($caseRoot)
$prepRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
foreach ($producerName in @('source-preflight-v43.ps1', 'freeze-v43.ps1', 'package-tree-v43.ps1')) {
    & {
        param($ProducerName, $PrepRoot, $CaseRoot)
        $tokens = $null; $errors = $null
        $ast = [Management.Automation.Language.Parser]::ParseFile((Join-Path $PrepRoot $ProducerName), [ref]$tokens, [ref]$errors)
        if ($errors.Count -ne 0) { throw "Producer parse failed: $ProducerName" }
        $functions = @($ast.FindAll({ param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -ceq 'Write-JsonNoOverwrite' }, $true))
        if ($functions.Count -ne 1) { throw "Expected one production single-use writer: $ProducerName" }
        Invoke-Expression $functions[0].Extent.Text
        $path = Join-Path $CaseRoot ($ProducerName + '.json')
        $value = [ordered]@{ status = 'SYNTHETIC'; goPermitted = $false; text = 'unchanged bytes' }
        Write-JsonNoOverwrite $path $value
        $original = [IO.File]::ReadAllBytes($path)
        $expected = (New-Object Text.UTF8Encoding($false)).GetBytes(($value | Microsoft.PowerShell.Utility\ConvertTo-Json -Depth 20) + "`n")
        if ([Convert]::ToBase64String($original) -cne [Convert]::ToBase64String($expected)) { throw 'Valid writer changed the serialization contract.' }
        $rejected = $false
        try { Write-JsonNoOverwrite $path $value } catch { $rejected = $true }
        if (-not $rejected -or [Convert]::ToBase64String([IO.File]::ReadAllBytes($path)) -cne [Convert]::ToBase64String($original)) { throw 'Existing receipt was not preserved.' }

        # Deterministically simulate a competing writer after the early existence
        # check, during serialization. No producer body or child process is run.
        $racePath = Join-Path $CaseRoot ($ProducerName + '.race.json')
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
        try { Write-JsonNoOverwrite $racePath $value } catch { $rejected = $true }
        if (-not $rejected -or [IO.File]::ReadAllText($racePath) -cne $sentinel) { throw "Competing receipt was overwritten: $ProducerName" }
    } $producerName $prepRoot $caseRoot
}
Write-Output "PASS_PRODUCER_SINGLE_USE_V43 producers=3 controls=9 goPermitted=false audit=$caseRoot"
