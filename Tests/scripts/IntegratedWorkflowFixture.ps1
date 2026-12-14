param([string]$Graph,[string]$Cli,[string]$Root)
$ErrorActionPreference='Stop';$enc=[Text.UTF8Encoding]::new($false)
function Assert($c,$m){if(!$c){throw $m}}
function Raw($p,$s){[IO.File]::WriteAllText("$Root/$p",[string]$s,$enc)}
function Save($p,$v){Raw $p ($v|ConvertTo-Json -Depth 30 -Compress)}
function Digest($p){$r=& $Cli stat --workspace $Root --path $p --hash --json|ConvertFrom-Json;Assert ($LASTEXITCODE -eq 0 -and $r.file.blake3) "hash $p";$r.file.blake3}
function Ref($p){[ordered]@{path=$p;blake3=(Digest $p)}}
$source=Digest src/a.cpp;$header=Digest src/work.hpp
$task=Get-Content "$Root/state/work-task.json" -Raw|ConvertFrom-Json
$fullPackage=Get-Content "$Root/state/work-returned-package.json" -Raw|ConvertFrom-Json
$oracle=Get-Content "$Root/state/work-returned-result.json" -Raw|ConvertFrom-Json
$leaf=Get-Content "$Root/state/work-leaf-result.json" -Raw|ConvertFrom-Json
$single=@()
foreach($s in $task.stages){
    $p="state/integrated-single-$($s.id).json"
    Save $p ([ordered]@{format=$task.format;workspace=$task.workspace;task=$task.task;stages=@($s)})
    $single+=@(Ref $p)
}
$combined=Ref state/work-task.json;$package=Ref state/work-returned-selection.json;$qualification=Ref state/work-leaf-selection.json
Assert ((Digest state/work-returned-package.json) -eq $oracle.packageBlake3 -and (Digest state/work-leaf-receipt.json) -eq $leaf.receiptBlake3) 'materialized warm artifacts'
function InvokeNative($label,$arguments){
    $sw=[Diagnostics.Stopwatch]::StartNew()
    $raw=[string](& $Graph @arguments)
    $rc=$LASTEXITCODE;$sw.Stop()
    Assert ($rc -eq 0) "integrated $label failed $raw"
    Raw "state/integrated-$label.json" $raw
    [pscustomobject]@{data=($raw|ConvertFrom-Json);bytes=$enc.GetByteCount($raw)+1;wallMs=$sw.Elapsed.TotalMilliseconds}
}
function TaskArgs($ref){@('--run-agent-task','--workspace',$Root,'--manifest',$ref.path,'--expect-manifest',$ref.blake3,'--authorize-task',$ref.blake3)}
function Arm($pair,$compact){
    $name=if($compact){'compact'}else{'full'}
    $stages=@();$elapsed=0.0;$bytes=0;$calls=0
    $refs=if($compact){@($combined)}else{$single}
    foreach($ref in $refs){
        $r=InvokeNative "$pair-$name-task-$calls" (TaskArgs $ref)
        Assert ($r.data.status -eq 'completed' -and !$r.data.nativeDispatchEntered -and !$r.data.sourceEditsPerformedByRunner) 'read-only stage task'
        $stages+=@($r.data.stageReceipts);$elapsed+=$r.wallMs;$bytes+=$r.bytes;$calls++
    }
    Assert ($stages.Count -eq $fullPackage.verification.stages.Count) 'stage count'
    for($i=0;$i -lt $stages.Count;$i++){
        $a=$stages[$i];$b=$fullPackage.verification.stages[$i]
        Assert ($a.id -eq $b.id -and $a.state -eq 'matched' -and $a.receiptBlake3 -eq $b.receiptBlake3 -and $a.receiptBytes -ceq $b.receiptBytes) 'same exact native stage'
    }
    $mode=if($compact){'summary'}else{'full'}
    $r=InvokeNative "$pair-$name-package" @('--prepare-work-package','--workspace',$Root,'--manifest',$package.path,'--expect-manifest',$package.blake3,'--mode',$mode)
    Assert ($r.data.packageBlake3 -eq $oracle.packageBlake3 -and $r.data.packageBytes -eq $oracle.packageBytes -and $(if($compact){$null -eq $r.data.packageContent}else{$r.data.packageContent -ceq $oracle.packageContent})) 'exact package identity'
    $elapsed+=$r.wallMs;$bytes+=$r.bytes;$calls++
    $r=InvokeNative "$pair-$name-receiver" @('--verify-work-package','--workspace',$Root,'--manifest',$package.path,'--expect-manifest',$package.blake3,'--expect-package',$oracle.packageBlake3)
    Assert ($r.data.status -eq 'independently_matched' -and $r.data.packageBlake3 -eq $oracle.packageBlake3 -and !$r.data.approvalAuthority -and !$r.data.testsExecuted) 'receiver native verification'
    $elapsed+=$r.wallMs;$bytes+=$r.bytes;$calls++
    $r=InvokeNative "$pair-$name-qualification" @('--prepare-qualification','--workspace',$Root,'--manifest',$qualification.path,'--expect-manifest',$qualification.blake3,'--mode',$mode)
    Assert ($r.data.receiptBlake3 -eq $leaf.receiptBlake3 -and $r.data.receiptByteCount -eq $leaf.receiptByteCount -and $(if($compact){$null -eq $r.data.receiptBytes}else{$r.data.receiptBytes -ceq $leaf.receiptBytes}) -and !$r.data.fullQualificationEstablished) 'qualification exact identity'
    $elapsed+=$r.wallMs;$bytes+=$r.bytes;$calls++
    [ordered]@{nativeCommandInvocations=$calls;responseBytes=$bytes;sumLocalProcessWallMs=$elapsed;stageHashes=@($stages.receiptBlake3);packageBlake3=$oracle.packageBlake3;qualificationBlake3=$leaf.receiptBlake3}
}
$pairs=@()
for($i=0;$i -lt 7;$i++){
    if($i%2 -eq 0){$a=Arm $i $false;$b=Arm $i $true;$first='full'}else{$b=Arm $i $true;$a=Arm $i $false;$first='compact'}
    Assert ($a.nativeCommandInvocations -eq 6 -and $b.nativeCommandInvocations -eq 4 -and $b.responseBytes -lt $a.responseBytes -and ($a.stageHashes -join ',') -eq ($b.stageHashes -join ',')) 'integrated pair equivalence'
    $pairs+=@([ordered]@{pair=$i;first=$first;full=$a;compact=$b;equivalent=$true})
}
Assert ((Digest src/a.cpp) -eq $source -and (Digest src/work.hpp) -eq $header -and (Digest state/work-returned-package.json) -eq $oracle.packageBlake3 -and (Digest state/work-leaf-receipt.json) -eq $leaf.receiptBlake3) 'final exact workspace evidence'
function Median($v){$a=@($v|Sort-Object);$a[3]}
$report=[ordered]@{format='wa17-integrated-paired-v1';pairs=$pairs;fullMedianMs=(Median @($pairs|ForEach-Object {$_.full.sumLocalProcessWallMs}));compactMedianMs=(Median @($pairs|ForEach-Object {$_.compact.sumLocalProcessWallMs}));fullMedianBytes=(Median @($pairs|ForEach-Object {$_.full.responseBytes}));compactMedianBytes=(Median @($pairs|ForEach-Object {$_.compact.responseBytes}));nativeCommandsFull=6;nativeCommandsCompact=4;warmArtifactsRequired=$true;connectorMeasured=$false;fullQualificationEstablished=$false;approvalAuthority=$false}
Save state/integrated-analysis.json $report
'WA17 seven alternating equivalent native workflow pairs passed'
