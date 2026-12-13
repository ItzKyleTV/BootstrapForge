# Independent offline qualification of one retained WA22b fixture.
param([Parameter(Mandatory)][string]$Cli,[Parameter(Mandatory)][string]$Evidence)
$ErrorActionPreference='Stop';$enc=[Text.UTF8Encoding]::new($false)
$Evidence=(Resolve-Path $Evidence).Path.Replace('\','/')
function A($c,$m){if(!$c){throw $m}}
function J($name){Get-Content "$Evidence/$name" -Raw|ConvertFrom-Json}
function Digest($p,$w=$Evidence){$x=& $Cli stat --workspace $w --path $p --hash --json|ConvertFrom-Json;A ($LASTEXITCODE -eq 0 -and $x.file.blake3) "hash $p";$x.file.blake3}
function Median($v){$a=@($v|Sort-Object);A ($a.Count -eq 3) 'three pairs required';$a[1]}
$q=J analysis.json;A ($q.format -eq 'wa22b-fixture-v1' -and $q.pairs.Count -eq 6 -and $q.refusals -eq 4 -and !$q.automaticPromotion -and $q.expected -eq 68) 'fixture'
$w=$q.workspace;$trees=@{};$context=$null;$rows=@()
foreach($cfg in @('Release','Debug')){
 $base=@();$trial=@();$baseTotal=@();$trialTotal=@();$peak=@();$available=@();$wins=0
 $pairs=@($q.pairs|Where-Object config -eq $cfg);A ($pairs.Count -eq 3) 'config pair count'
 foreach($p in $pairs){
  A ($p.first -eq $(if($p.pair%2 -eq 0){'serial'}else{'parallel'})) 'alternation'
  $totals=@{}
  foreach($arm in @('serial','parallel')){
   $a=$p.$arm;$n=$a.name;$m=J "$n-selection.json";$r=J "$n-result.json"
   A ($m.format -eq 'fresh-build-telemetry-v1' -and $m.configuration -eq $cfg -and $m.parallel -eq $(if($arm -eq 'serial'){1}else{4}) -and $m.buildDirectory -eq $a.buildDirectory -and !$trees.ContainsKey($m.buildDirectory)) 'unique selected tree'
   $trees[$m.buildDirectory]=$true
   $key=($m.references|ConvertTo-Json -Compress -Depth 8)+$m.cmakeBlake3+$m.ctestBlake3+($m.resources|ConvertTo-Json -Compress)
   if($null -eq $context){$context=$key};A ($key -ceq $context) 'same selected source/tool/resource context'
   foreach($ref in $m.references){A ((Digest $ref.path $w) -eq $ref.blake3 -and (Digest $ref.path) -eq $ref.blake3) 'exact source reference'}
   A ($r.manifestBlake3 -eq (Digest "$n-selection.json") -and $r.status -eq 'fresh_build_and_tests_observed' -and $r.exitCode -eq 0 -and $r.configuration -eq $cfg -and $r.parallel -eq $m.parallel -and $r.testParallel -eq 1 -and $r.exclusiveNewDirectoryCreated -and $r.allTestsPassed -and !$r.automaticPromotion -and !$r.completeInputCoverageVerified -and !$r.executionAuthenticated -and !$r.resourceReservationEnforced -and $r.requiresFullQualification) 'native scope'
   A (($r.stages.name -join ',') -eq 'configure,default_build,inventory_before_tests,all_tests,inventory_after_tests' -and $r.inventory.tests.Count -eq 1 -and $r.inventory.tests[0].name -eq 'ATest') 'all stages and tests'
   $total=0
   foreach($s in $r.stages){
    $b=[byte[]]::new($s.logHex.Length/2);for($i=0;$i -lt $b.Length;$i++){$b[$i]=[Convert]::ToByte($s.logHex.Substring($i*2,2),16)}
    $f="$n-$($s.name).raw";[IO.File]::WriteAllBytes("$Evidence/$f",$b)
    A ($s.execution.combinedLogBytes -eq $b.Length -and $s.execution.combinedLogBlake3 -eq (Digest $f) -and $s.execution.rootExitCode -eq 0 -and $s.execution.jobQuiescent -and $s.telemetry.activeProcesses -eq 0 -and $s.telemetry.memoryAvailable -and $s.telemetry.totalProcesses -eq $s.execution.jobProcessCount -and $s.telemetry.peakJobCommitBytes -gt 0 -and !$s.telemetry.physicalWorkingSetMeasured) 'log and job telemetry'
    $total+=$s.execution.wallMilliseconds
    if($s.name -eq 'all_tests'){A ($enc.GetString($b) -match '100% tests passed, 0 tests failed out of 1') 'test success'}
   }
   $artifact=$r.artifacts[0];A ($r.artifacts.Count -eq 1 -and (Digest $artifact.path $w) -eq $artifact.blake3) 'live executable identity'
   & "$w/$($artifact.path)";A ($LASTEXITCODE -eq 0) 'independent semantic replay'
   $b=$r.stages[1];A ($b.execution.wallMilliseconds -eq $a.buildMs -and $b.telemetry.peakJobCommitBytes -eq $a.peakCommitBytes -and $r.resourcesBeforeBuild.allowedParallel -ge $r.parallel) 'timing binding'
   $totals[$arm]=$total
   if($arm -eq 'parallel'){
    $peak+=@($a.peakCommitBytes);$available+=@($r.resourcesBeforeBuild.availablePhysicalMiB-$m.resources.reservedMemoryMiB)
   }
  }
  $base+=@($p.serial.buildMs);$trial+=@($p.parallel.buildMs);$baseTotal+=@($totals.serial);$trialTotal+=@($totals.parallel)
  if($p.parallel.buildMs -lt $p.serial.buildMs){$wins++}
 }
 $bm=Median $base;$tm=Median $trial;$bt=Median $baseTotal;$tt=Median $trialTotal
 $maxPeak=($peak|Measure-Object -Maximum).Maximum
 $minAvailable=($available|Measure-Object -Minimum).Minimum
 $memoryGate=1.5*$maxPeak/1MB -le $minAvailable
 $improvement=100*($bm-$tm)/$bm
 $passed=$improvement -ge 15 -and $wins*5 -ge 3*4 -and $tt -le 1.05*$bt -and $memoryGate
 $rows+=@([ordered]@{configuration=$cfg;baselineSlots=1;candidateSlots=4;baselineBuildMedianMs=$bm;candidateBuildMedianMs=$tm;buildImprovementPercent=$improvement;baselineStageMedianMs=$bt;candidateStageMedianMs=$tt;wins=$wins;maxCandidateJobCommitBytes=$maxPeak;minimumObservedAvailableAfterReserveMiB=$minAvailable;memoryMarginMultiplier=1.5;memoryGatePassed=$memoryGate;measurementGatePassed=$passed;fixtureOnlyRecommendedSlots=$(if($passed){4}else{1});productionRecommendation=$null})
}
$reasons=[ordered]@{auth='fresh_build_authorization';existing='fresh_build_destination_exists_or_unavailable';budget='fresh_build_resource_budget';stale='coordination_reference_changed'}
foreach($n in $reasons.Keys){$r=J "$n-result.json";A ($r.exitCode -eq 2 -and $r.reason -eq $reasons[$n]) 'refusal'}
A ($trees.Count -eq 12) 'distinct fresh builds'
$out=[ordered]@{format='wa22b-independent-advice-v1';workspace=$w;measurements=$rows;freshTrees=12;stageLogs=60;semanticReplays=12;refusals=4;automaticPromotion=$false;historicalExecutionAuthenticated=$false;representativeProductionWorkload=$false}
[IO.File]::WriteAllText("$Evidence/independent-advice.json",($out|ConvertTo-Json -Depth 12),$enc)
$out|ConvertTo-Json -Depth 12
