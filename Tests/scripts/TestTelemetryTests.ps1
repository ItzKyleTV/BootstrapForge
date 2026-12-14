param([string]$Graph,[string]$Cli,[string]$CMake,[string]$Evidence)
$ErrorActionPreference='Stop';$enc=[Text.UTF8Encoding]::new($false)
$root=(Join-Path $env:LOCALAPPDATA ('bf-telemetry-'+[Guid]::NewGuid().ToString('N'))).Replace('\','/')
$Evidence=Join-Path $Evidence ([Guid]::NewGuid().ToString('N'));New-Item -ItemType Directory $root,$Evidence,"$root/events"|Out-Null
function A($c,$m){if(!$c){throw $m}}
function Raw($p,$s){[IO.File]::WriteAllText("$root/$p",[string]$s,$enc)}
function Save($p,$v){Raw $p ($v|ConvertTo-Json -Depth 25 -Compress)}
function Digest($p,$w=$root){$x=& $Cli stat --workspace $w --path $p --hash --json|ConvertFrom-Json;A ($LASTEXITCODE -eq 0 -and $x.file.blake3) "digest $p";$x.file.blake3}
function Ref($p){[ordered]@{path=$p;blake3=(Digest $p)}}
function Run($name,$exe,$arguments){
 $ErrorActionPreference='Continue';& $exe @arguments *> "$Evidence/$name.log";$rc=$LASTEXITCODE;$ErrorActionPreference='Stop';A ($rc -eq 0) "$name exit $rc"
}
Raw CMakeLists.txt @'
cmake_minimum_required(VERSION 3.28)
project(TelemetryFixture LANGUAGES CXX)
enable_testing()
foreach(t Setup A B C D Cleanup Serial)
 add_executable(${t} fixture.cpp)
 target_compile_definitions(${t} PRIVATE TEST_NAME="${t}")
 target_compile_features(${t} PRIVATE cxx_std_23)
 add_test(NAME ${t} COMMAND ${t})
 set_tests_properties(${t} PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/events")
endforeach()
set_tests_properties(Setup PROPERTIES FIXTURES_SETUP context)
set_tests_properties(A B C D PROPERTIES FIXTURES_REQUIRED context)
set_tests_properties(A B PROPERTIES RESOURCE_LOCK shared)
set_tests_properties(D PROPERTIES DEPENDS A)
set_tests_properties(Cleanup PROPERTIES FIXTURES_CLEANUP context)
set_tests_properties(Serial PROPERTIES RUN_SERIAL TRUE)
'@
Raw fixture.cpp @'
#define NOMINMAX
#include <Windows.h>
#include <fstream>
#include <vector>
#include <string>
int main(){
 const std::string n=TEST_NAME;
 const auto begin=GetTickCount64();
 std::vector<unsigned char> mem(8*1024*1024,17);
 Sleep(n=="Setup"||n=="Cleanup"?70:350);
 const auto end=GetTickCount64();
 std::ofstream f(n+".txt",std::ios::trunc);
 f<<begin<<" "<<end<<" "<<static_cast<int>(mem.at(0));
 f.close();return f?0:1;
}
'@
Run configure $CMake @('-S',$root,'-B',"$root/build",'-G','Visual Studio 17 2022','-A','x64')
$ct=Join-Path (Split-Path $CMake) ctest.exe;$cthash=Digest ctest.exe (Split-Path $ct)
$results=@()
foreach($cfg in @('Release','Debug')){
 Run "$cfg-build" $CMake @('--build',"$root/build",'--config',$cfg,'--parallel','2')
 $inv="$cfg-inventory.json";$raw=[string](& $ct --test-dir "$root/build" -C $cfg --show-only=json-v1 | Out-String);A ($LASTEXITCODE -eq 0) 'inventory';Raw $inv $raw
 $m=[ordered]@{format='test-telemetry-selection-v1';workspace=$root.ToLowerInvariant();buildDirectory='build';configuration=$cfg;inventory=(Ref $inv);ctestPath=$ct.Replace('\','/');ctestBlake3=$cthash;references=@((Ref CMakeLists.txt),(Ref fixture.cpp),(Ref build/CMakeCache.txt),(Ref build/CTestTestfile.cmake));parallel=1;timeoutMilliseconds=20000;resources=[ordered]@{reservedLogicalProcessors=1;reservedMemoryMiB=1024;memoryMiBPerSlot=128}}
 function Trial($name,$parallel,$code=0,$reason='',$badAuth=$false){
  $m.parallel=$parallel;$p="$name-selection.json";Save $p $m;$hash=Digest $p;$auth=if($badAuth){'1'*64}else{$hash}
  $raw=[string](& $Graph --run-test-telemetry --workspace $root --manifest $p --expect-manifest $hash --authorize-tests $auth);$rc=$LASTEXITCODE;Raw "$name-result.json" $raw;$r=$raw|ConvertFrom-Json
  A ($rc -eq $code) "$name rc=$rc $raw"
  if($code){A ($r.reason -eq $reason) "refusal $name $raw";return}
  A ($r.status -eq 'all_tests_observed' -and $r.registeredTests -eq 7 -and $r.allTestsPassed -and !$r.automaticPromotion -and !$r.resourceReservationEnforced -and $r.requiresFullQualification) 'scope'
  $s=$r.stages[1];$t=$s.telemetry;A ($s.name -eq 'all_tests' -and $t.memoryAvailable -and $t.peakJobCommitBytes -gt 0 -and $t.totalProcesses -ge 8 -and $t.activeProcesses -eq 0) 'actual job telemetry'
  A ($t.totalProcesses -eq $s.execution.jobProcessCount) "job count identity"
  $times=@{}
  foreach($n in @('Setup','A','B','C','D','Cleanup','Serial')){
   $v=(Get-Content "$root/events/$n.txt" -Raw).Split(' ');A ($v.Count -eq 3 -and $v[2] -eq 17) 'event';
   $times[$n]=[ordered]@{begin=[long]$v[0];end=[long]$v[1]}
   Move-Item "$root/events/$n.txt" "$Evidence/$name-$n.txt"
  }
  function Overlap($a,$b){$times[$a].begin -lt $times[$b].end -and $times[$b].begin -lt $times[$a].end}
  foreach($n in @('A','B','C','D')){A ($times[$n].begin -ge $times.Setup.end -and $times.Cleanup.begin -ge $times[$n].end) 'fixture order'}
  A ($times.D.begin -ge $times.A.end -and !(Overlap A B)) 'dependency/lock'
  foreach($n in @('Setup','A','B','C','D','Cleanup')){A (!(Overlap Serial $n)) 'run serial'}
  $overlaps=0;foreach($a in @('A','B','C','D')){foreach($b in @('A','B','C','D')){if($a -lt $b -and (Overlap $a $b)){$overlaps++}}}
  A ($(if($parallel -eq 1){$overlaps -eq 0}else{$overlaps -gt 0})) 'actual concurrency'
  [ordered]@{parallel=$parallel;wallMs=$s.execution.wallMilliseconds;peakJobCommitBytes=$t.peakJobCommitBytes;peakProcessCommitBytes=$t.peakProcessCommitBytes;user100ns=$t.totalUser100ns;kernel100ns=$t.totalKernel100ns;overlaps=$overlaps;events=$times}
 }
 for($i=0;$i -lt 3;$i++){
  if($i%2 -eq 0){$a=Trial "$cfg-$i-serial" 1;$b=Trial "$cfg-$i-parallel" 2;$first='serial'}else{$b=Trial "$cfg-$i-parallel" 2;$a=Trial "$cfg-$i-serial" 1;$first='parallel'}
  $results+=@([ordered]@{config=$cfg;pair=$i;first=$first;serial=$a;parallel=$b})
 }
 Trial "$cfg-auth" 1 2 test_telemetry_authorization $true
 $m.resources.reservedLogicalProcessors=256;Trial "$cfg-budget" 2 2 test_telemetry_resource_budget;$m.resources.reservedLogicalProcessors=1
 $old=$m.inventory.blake3;$m.inventory.blake3='1'*64;Trial "$cfg-stale" 1 2 coordination_reference_changed;$m.inventory.blake3=$old
}
Save analysis.json ([ordered]@{format='wa22a-telemetry-fixture-v1';workspace=$root;pairs=$results;refusals=6;allConstraintsVerified=$true;automaticPromotion=$false})
Get-ChildItem $root -File|Copy-Item -Destination $Evidence
"WA22a fixture=$root evidence=$Evidence"
