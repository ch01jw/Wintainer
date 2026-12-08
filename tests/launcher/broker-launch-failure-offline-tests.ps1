# The real Invoke-Dbictl wrapper with only the executable boundary substituted.
# Refusal/uncertainty must not become a broker shutdown or a repeated start.
$ErrorActionPreference='Stop'
$source=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\scripts\dbi-workspace.ps1'))
$tokens=$null; $errors=$null
$ast=[Management.Automation.Language.Parser]::ParseFile($source,[ref]$tokens,[ref]$errors)
if($errors){throw 'Launcher parse failed'}
$function=$ast.Find({param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'Invoke-Dbictl'},$true)
if(-not $function){throw 'Invoke-Dbictl missing'}
Invoke-Expression $function.Extent.Text
$dbictl='Invoke-FakeDbictl'
$Root='C:\Wintainer fixture root'
function Say([string]$message) {throw "Unexpected recovery: $message"}
function Invoke-FakeDbictl {
 $script:calls++
 $global:LASTEXITCODE=3
 return (@{error=@{code=$script:failureCode;message='deliberate fixture refusal'}}|ConvertTo-Json -Compress)
}
foreach($code in @('broker_context_query_failed','broker_launch_failed','broker_launch_handshake_failed','broker_launch_cleanup_uncertain','broker_launch_identity_mismatch','broker_desktop_unavailable')){
 $script:failureCode=$code; $script:calls=0; $script:foreignBrokerKept=$false
 $result=Invoke-Dbictl @('workspace','start','--root',$Root,'--confirm-start')
 if($script:calls -ne 1 -or $result.Code -ne 3 -or $result.Json.error.code -ne $code -or $script:foreignBrokerKept){throw "Failure was lost or retried: $code"}
 Write-Output "PASS $code is returned once; no shutdown or retry"
}
