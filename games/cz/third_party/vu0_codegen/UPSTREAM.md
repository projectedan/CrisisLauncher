# Upstream / local adaptation
User approved download2026-11-11. GPL-3.0; COPYING from vendored GPL runtime.
https://github.com/yanm1103/War_of_the_Monsters_recomp/blob/master/tools/vu0native.py
OriginalSHA25606D6D451F58EDF7B210FC4AC1E714EA4C2F52756AC6DBC0C4EEAD610BB1A74DD
https://github.com/yanm1103/War_of_the_Monsters_recomp/blob/master/native/runtime/wotm_vu0_native.cpp
OriginalSHA256205B7453BA556844CA0BCBAF845179DC0E17FD7E714E9FD73CBC33E6810ADFC3
Local generator targets only measured TC3 entry0, adds RSQRT/Q13-cycle publication, import guard.
Native helper adapted in src/game/tc3_vu0_native.cpp. Generated code under generated/vu0 never commit.
Only fixed straight-line52cycle program accepted; budget<52 or mismatchedcode => interpreter, no budget relaxation.
