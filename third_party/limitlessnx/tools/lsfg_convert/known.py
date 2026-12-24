# SPDX-License-Identifier: MIT
"""Shader sets this tool converts, by sha256 of the DLL's SPIR-V modules
352..400 (convert.source_id()) or, for a DLL without them, of its Direct3D
modules 254..302 (convert.source_id_dxbc()). Each lists the sha256 of the
46 GLSL files it must make and the sha256 of each compiled module (DKSH,
o2n-uam), so a wrong conversion or another uam stops before anything is
written. LSFG3's SPIR-V and Direct3D sets hold the same network, so both
entries share one list."""

# convert.uam_code() of the o2n-uam the 'dksh' lists are from: the code it
# makes of limitlessNX's own shaders. A uam with another one makes other
# network modules too, so the lists have to be made again
# (tools/pin_network.py in limitlessNX's source).
UAM_CODE = 'b18b46afe5508b06a64bf21a52c3b6b08b1370564207c88a2ae714ba56532b1b'

_LSFG3 = {
    'glsl': {
        'conv_m1_o1__p_alpha1': 'd69d25ee48499952148512f828c96e2dccd07331f46971d8558570a664f8e1db',
        'conv_m1_o1__p_delta6': '242a3bf3a8f953dbbc0113cad017a0c4cfa24dfd976b3ed722370e4929478c9e',
        'conv_m1_o1__p_delta7': '9b9748dafbecbffb035ea535499ae5a61c0b5a321fdea4657d4b04dfcf7cc383',
        'conv_m1_o1__p_delta8': 'cb2ca784f8b11ccb2332cac6c6a83aaaae94d9cd2fb9d9e184a81a3d466c7063',
        'conv_m1_o2_2x__p_alpha2': 'f8a648bd327e18a339ca6cb54c2d31c5f0e71fff7933481951fe939f42974f35',
        'conv_m2_o2__p_alpha3': '77b6123847cb1895c1ba296d60411fb4f08cf45bf3bf4a33a67b515d56ba23a9',
        'conv_m2_o2__p_beta1': '8e10457ca51cda9a11246505a4bd382aecbf3887789d85f73fa078082229197b',
        'conv_m2_o2__p_beta2': 'bc2193a5774f474dfee94642b9a590466c1ca0350743b630df495dc29dbafee2',
        'conv_m2_o2__p_beta3': 'f0e77ab6127cbf63abc96343ebd061ea2512d57e2ea7b58abee9d84fb3620ceb',
        'conv_m2_o2__p_delta2': 'ae38927f5c9be2524801306e8a7c18d35bd35ee4ac86c4c432b52edbcc463446',
        'conv_m2_o2__p_delta3': 'b5398fccd02824695c1c4b304c3ca0ccf4750eb7d1bde9e4ca672f0d05e42c6b',
        'conv_m2_o2__p_gamma2': '284f22ec9dcd0a8df3d15c29e6d9bcd8e0fa05c8bdb258cbbd854d0f850f79d0',
        'conv_m2_o2__p_gamma3': '63e0e90c6da8c20e99dc7366c16d882dfe06955511a9c1bf26fe6161dcf767ee',
        'conv_m2_o2__q_alpha1': '96a64719984c22fddde12946fe9dc2cc6faaaf0f69413401135085089baffc5f',
        'conv_m2_o2__q_beta1': 'e0f5f9dbd25a3877a3c763a70edfc8dd6242e43e3f4b11e3dcd7262578ef72dd',
        'conv_m2_o2__q_beta2': '8aa2a75a770a3fc461d6498a7f7f342300ad85b47b501a6faed8490c9f1f41f9',
        'conv_m2_o2__q_beta3': 'a90cae527d2ffe351f1bea64387d828798ff6b7d5e6b9f4f4a1582180df02a62',
        'conv_m2_o2__q_delta6': 'd6bd326260ade10f72f08e8e4f40615a48114edc8bc7004edf57355dd762516c',
        'conv_m2_o2__q_delta7': '4ebf365e771d26bc769446ea4baf9c1fc00568d760a97b8effac454e5d64705d',
        'conv_m2_o2__q_delta8': '4f0e6963465cd85633de6f6060b60c98bfe9182c725a3968ad076e263884658f',
        'conv_m2_o4_2x__q_alpha2': 'e0e43e331d3511f614c8869b36de76793c975435f2e05514e2b2b51edb78e202',
        'conv_m2s1_o2__p_delta1': '1a70cb19975fd171c659916c0e873b4ed6236ac2c6284b4fc1dad37b24817211',
        'conv_m2s1_o2__p_gamma1': 'bd87c59a35ac86ff1b7b0c7cdf191c83380e0e41094293d7d5afffe8eeb137e7',
        'conv_m2s1_o4__q_delta1': '5a45c585a190bf7992ddadeca24933403d5f6d17799894f9df7c661b1127dd41',
        'conv_m2s1_o4__q_gamma1': '92d67fa05e39d5b51ad307a77c55ea1f3069228afdab03acdb76eb2a26556456',
        'conv_m4_o4__q_alpha3': '40afcf5eb3c4c9d7a00f647c5cf6630a1d7cb744a49d8d0ec1ca3a426cb10b2e',
        'conv_m4_o4__q_delta2': '9a6de8536954eddb985f1b411d261a8dff270240ace5918a424398f12d9582ad',
        'conv_m4_o4__q_delta3': '0338137e0c65a5c85c368caf0e8a5483f3e1722452b97780cd69ca349cb3d16e',
        'conv_m4_o4__q_gamma2': 'f04cd9180d9d7aada4fc9cd3f0313cb55b1550eb00f4e6481107a957e92a8b36',
        'conv_m4_o4__q_gamma3': 'b6773ff3b8e79036916522446397b9d7f2f21fcf55c089f4c65e6d579be875f9',
        'conv_s1_o1_2x__p_alpha0': '5131a30d89a38c9fd6948057e589035a2aed79ecca19786554dec4d21cb12d7b',
        'conv_s1_o2_2x__q_alpha0': 'eb104af54750fbe67b1ef1b63d59b2022d9447edb4ef38d10ad9b0bb0b16f0e0',
        'corr_flow_p__p_gamma0': '135d6f71f87beb1d6f472ea137442ea41d59c09037bbd7a56bb6de63feb545fd',
        'corr_flow_q__q_gamma0': '9c19de4cafe211661a310908cdfca62cb99ec7c2524d2757221131005ad53544',
        'corr_mix_dual_p__p_delta5': '7d0f43eb2d318a4ac0a99111ac9f45b6cf77949e7b9bcb6ab1183f8aaa8c9c4b',
        'corr_mix_dual_q__q_delta5': 'c0ab91c58bc5eb5e0fff4a1a0ad93b8ac6b2886864f34fc415be95c7bcd457b2',
        'corr_mix_mask_p__p_beta0': '771c45bc785fa4fd62ea68ba01087fb3bf4f3f955aeb0012b0f0a3b91e10fa45',
        'corr_mix_mask_q__q_beta0': 'b2a457d1b14b55057ff139aa4394c6303af37f818ef4fe769f8d2e0348d9cd78',
        'flow_residual_m1__p_delta9': '179c5dc882b5a3c61ea9759bfd60b932305f011ab1da3d71b6a09e829b97650b',
        'flow_residual_m2__q_delta9': '46e3efbc1b3564fefa86ec90ada2b04a383a050778ffd9f7fd62e7bc7309e407',
        'flow_update_m2__p_delta4': '2ed2c6479fa703b2938386c9a12fc088baf13a63b5c19e784f182e9f3c0670f7',
        'flow_update_m2__p_gamma4': 'bc4617d0999dcc3f4779f46b69ec65c753401b5176776bd56b73049be141a71a',
        'flow_update_m4__q_delta4': '9133bd1de007e2d5cd9acfa0d3a30cbf6fcd60b2df94f958643a719dd74c6f76',
        'flow_update_m4__q_gamma4': 'f727952401d37278bb32672a1f0c2b2cca241891ac8762cd5ce9a4bf5f2ee15a',
        'guide_mips__p_beta4': 'c2c279326116def3b7aa126a28f6954d013b35b1027678e2051aeb926f9c95a0',
        'guide_mips__q_beta4': 'a25e4e2f1a16ef76f564bc560889f714ead2c719090a241688b665a1d10fc49b',
    },
    # o2n-uam's output for each GLSL above (the uam limitlessNX is tested with).
    'dksh': {
        'conv_m1_o1__p_alpha1': 'a132c285713e8bd00992d9edf4e34982db5f8f5d8ec837837ea8e819d9225f84',
        'conv_m1_o1__p_delta6': '97258684fe50687b728829f5f9ae2856c403784a71cf3e5e71a195b19c380070',
        'conv_m1_o1__p_delta7': 'c6c7c53aa12ae5bb3938de1317de7631fc1bbb6dcbc31dc7b3d99bd91e49b934',
        'conv_m1_o1__p_delta8': '5301b57e667183a7f7e80ea56fe1e52d4a6e3ba39f3e83cd62413ce4bd56f73a',
        'conv_m1_o2_2x__p_alpha2': '7c57bca04f711e65c3b324e880f0503b574ef0f960111564ddeb29b4223f77ea',
        'conv_m2_o2__p_alpha3': '5029185020723af107167d14b735a2d7d815652677d204d9c083fd461569433c',
        'conv_m2_o2__p_beta1': 'b332ba6059a7117415afdb82e26d302caaa4a839dde66d062e0fbdeeb6398340',
        'conv_m2_o2__p_beta2': '2c315ebde9670059678e8d628ce0154890bc57f035918e2bdb66387f41e63917',
        'conv_m2_o2__p_beta3': '9eb69c1fb55df15f9ea04439192523a258194947e161346d31caa21c433617f1',
        'conv_m2_o2__p_delta2': 'e1dde467cf0302420fee82c50530bf6f3475d5d381755b5f6d76f1f078bd2d47',
        'conv_m2_o2__p_delta3': '845babf6012152da4bddaf0ac116d67056f92a2b411c4d0f8ad1a95b1d5b3b8b',
        'conv_m2_o2__p_gamma2': 'ceee296f5213b6c7bbc9b2eaa196f31a24bed9bcfabc6e19e2a656d90758d6be',
        'conv_m2_o2__p_gamma3': '30309153ae77e8a30aee905c8d51b7e9337699200c3efa6f8046fda06d6af75d',
        'conv_m2_o2__q_alpha1': '3c506157a3a8b588eac796c21c646b7a3df739410977760b0fc0d5d71cad906c',
        'conv_m2_o2__q_beta1': 'cbae71d5e2ccae87866539a754dff15dc5532889a2bfa0d6f327a61513d652f5',
        'conv_m2_o2__q_beta2': '9ee5371d9874c4c04e53625e0a6bff5d7f736eb05614e782c5bd8b28d78b12a0',
        'conv_m2_o2__q_beta3': 'b4421a093767312ef7461ddd264654fc4f1f5036f6145805a79a9a8f600afe8c',
        'conv_m2_o2__q_delta6': 'c8b7c56621c1e2526a7afba5d795f56e6da68f9222eff4ee2144abd5903afbdf',
        'conv_m2_o2__q_delta7': '3b89dbb4f6dc61412e5537a9726c5b8745cb0e3778750d2cff7f7833ee343ef5',
        'conv_m2_o2__q_delta8': '70bd5487e0bd91d4c013a11a5863a186d2fcfd29b0a40e83328137cc5c7ba84d',
        'conv_m2_o4_2x__q_alpha2': '7095e4b3fddb7e40d28c87aa27bfd1ee06c62107fe8e1073eaaf86e4d94e7464',
        'conv_m2s1_o2__p_delta1': '062494bdcb85c956156b1360d843a1b07b65dd3c32452fbd1ca02251bf7e45a8',
        'conv_m2s1_o2__p_gamma1': 'f1cc6cf277406c028ab7d3ab5cabbd33f7d022754e4391ef3044d0fd1840c1b1',
        'conv_m2s1_o4__q_delta1': 'b9127c90b2602d84ce0b3c1333d29b1d662f4f9f8fab0c6bf468df21e04d8a72',
        'conv_m2s1_o4__q_gamma1': 'e78e89859d547cbf42e876a2eb925efb8fe140fef123a06ff4ffd09143ca6096',
        'conv_m4_o4__q_alpha3': 'db3683d28ead77e71c9bd8672f52ba96f4c9da8f0082de671a4d4c18ed26c193',
        'conv_m4_o4__q_delta2': '67799d188b8017e4b52b400536f430a0cc2dab60088f6262b888696a4e0bdcb0',
        'conv_m4_o4__q_delta3': '82c3a8cf3facdb11df2ce68e97c276298b1935ec62249a3f1fc95fcb5f052004',
        'conv_m4_o4__q_gamma2': 'b4f126648ca893d9ceaa51bbcbf451ee5e38364008129e058098b0a9e10d525d',
        'conv_m4_o4__q_gamma3': 'fb33010f4275fd00c94c5bc193892661ce5bb4be456faa25654b62889f7c4b30',
        'conv_s1_o1_2x__p_alpha0': '7ef5431587fa888f850f3c3feea171cffa60f271569cd89b186dd7f69c236f92',
        'conv_s1_o2_2x__q_alpha0': '560b0570a0a9afbcf4516896b1c9837a672dc1b80bc2fd2101f4aa8590fd0864',
        'corr_flow_p__p_gamma0': '204c0a6077e232100285f7a7ec2d0cd862dc47269fc5d0545389c5147a9c3a6d',
        'corr_flow_q__q_gamma0': '6919d5eb9a3843670c1be81a037252cb18a8e72029a1a6e3e2c2d1181c77562e',
        'corr_mix_dual_p__p_delta5': 'a714a57547ee8219256914f0defd5717d6c843947afd159aeb3c42c4f962609c',
        'corr_mix_dual_q__q_delta5': 'f4c6189e8adb7f071652289a6f1f631bac76c1e2ed1a2c36525318a824510daa',
        'corr_mix_mask_p__p_beta0': '06d630b9cfdc9c0188984e5a9d2f2b218d88c41f79b86fb935976455652c6156',
        'corr_mix_mask_q__q_beta0': 'd17f67d5cc0bf81ec89d02734a85496ec41658ebd5a54562f7572ef0cf9d7bde',
        'flow_residual_m1__p_delta9': 'e195e7d6255efbeeae04e4f08bb0cd7ee1b23df7637eff26b9ba7bde35c6a3d0',
        'flow_residual_m2__q_delta9': '32aead13d58cdd3e62e52e311b2f9b2f20624fb916401619431c336efb62c483',
        'flow_update_m2__p_delta4': '9754a76abe90d5378ee818e647fe599648faaa2c139af5b014e3b90129ee380f',
        'flow_update_m2__p_gamma4': 'd273c678c1e301bd13d0cb14c9d797ca965ad4955f4e22be5de576e8b6c25ba5',
        'flow_update_m4__q_delta4': '9cba0ffe4752bdb9fb1dee964e62dfa0b52803be79257d44a7d43a0386d8e843',
        'flow_update_m4__q_gamma4': '2a703a4afe5e3734f4c389d059c28abe4a894cf798aad873ec628512e5d0c09f',
        'guide_mips__p_beta4': 'eb916ceb24fb2ff35349f1708e252fb949fe3c34e47014765e26396bbcfcbb50',
        'guide_mips__q_beta4': 'c17f148a18ada5d09b2b695cdfc971a9f777b06071f4c86bab9aad4d3d51d236',
    },
}

KNOWN = {
    '58b2a9cb77b7d1f41556477ffe18562133d6dc9d70e50914968cfbcba3f85550': dict(
        _LSFG3, label='LSFG3 of Lossless.dll sha256 626b196d...f0eb (2026-12-20)'),
    'b218ce52555d07890d9dd0a6bd4792bdfb7a274620bfbfb261b4cea4cffa844c': dict(
        _LSFG3, label='LSFG3 (Direct3D) of Lossless.dll sha256 91bf76c2...d540 (2026-12-20)'),
}
