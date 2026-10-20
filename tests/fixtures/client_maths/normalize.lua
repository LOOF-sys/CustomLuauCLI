local out = {}
local function hex(s) return (string.gsub(s, ".", function(c) return string.format("%02x", string.byte(c)) end)) end
do local ok, r = pcall(utf8.nfcnormalize, "\225\132\146\225\133\169\225\134\171\225\132\145\225\133\176\225\134\187\225\132\143\225\133\181\225\135\129\225\132\137\225\133\181\225\134\182\225\132\140\225\133\164\225\134\187\225\132\141\225\133\162\225\135\129\65\204\145\225\132\144\225\133\175\225\134\182\225\132\132\225\133\181\225\134\173") out[#out+1] = "NORM| nfc_sample " .. (ok and hex(r) or ("ERR " .. tostring(r))) end
do local ok, r = pcall(utf8.nfdnormalize, "\236\162\144\237\150\132\234\184\186\236\136\158\235\146\129") out[#out+1] = "NORM| nfd_sample " .. (ok and hex(r) or ("ERR " .. tostring(r))) end
do local ok, r = pcall(utf8.nfcnormalize, "\225\132\128\225\133\161") out[#out+1] = "NORM| nfc_LV " .. (ok and hex(r) or ("ERR " .. tostring(r))) end
do local ok, r = pcall(utf8.nfcnormalize, "\225\132\128\225\133\161\225\134\168") out[#out+1] = "NORM| nfc_LVT " .. (ok and hex(r) or ("ERR " .. tostring(r))) end
do local ok, r = pcall(utf8.nfcnormalize, "\234\176\128\225\134\168") out[#out+1] = "NORM| nfc_syl_T " .. (ok and hex(r) or ("ERR " .. tostring(r))) end
do local ok, r = pcall(utf8.nfdnormalize, "\234\176\128") out[#out+1] = "NORM| nfd_syl " .. (ok and hex(r) or ("ERR " .. tostring(r))) end
do local ok, r = pcall(utf8.nfdnormalize, "\234\176\129") out[#out+1] = "NORM| nfd_sylT " .. (ok and hex(r) or ("ERR " .. tostring(r))) end
do local ok, r = pcall(utf8.nfcnormalize, "\234\176\129") out[#out+1] = "NORM| nfc_syl " .. (ok and hex(r) or ("ERR " .. tostring(r))) end
do local ok, r = pcall(utf8.nfdnormalize, "\225\132\128\225\133\161") out[#out+1] = "NORM| nfd_LV " .. (ok and hex(r) or ("ERR " .. tostring(r))) end
do local ok, r = pcall(utf8.nfcnormalize, "\65\204\145") out[#out+1] = "NORM| nfc_A0311 " .. (ok and hex(r) or ("ERR " .. tostring(r))) end
do local ok, r = pcall(utf8.nfdnormalize, "\200\130") out[#out+1] = "NORM| nfd_0202 " .. (ok and hex(r) or ("ERR " .. tostring(r))) end
print(table.concat(out, string.char(10)))
