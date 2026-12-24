#pragma once

#include <string>
#include <array>
#include "runtimexor.h"

namespace detail {

    template <class T, std::size_t N, std::size_t... I>
    constexpr std::array<std::remove_cv_t<T>, N>
        to_array_impl(T(&a)[N], std::index_sequence<I...>)
    {
        return { {a[I]...} };
    }

}

template <class T, std::size_t N>
constexpr std::array<std::remove_cv_t<T>, N> to_array(T(&a)[N])
{
    return detail::to_array_impl(a, std::make_index_sequence<N>{});
}


namespace OpenSSLPublicKey {

	inline std::string CorePublicKey()
	{
		static const char obfuscateKey = 775;
		static constexpr const auto publicSigningKey = compileXOR(::to_array(R"(
-----BEGIN PUBLIC KEY-----
MIICIjANBgkqhkiG9w0BAQEFAAOCAg8AMIICCgKCAgEA0CYSA5VQM6pl2xABxDA6
kl6kK8n3Jv1Jp61p1+VBciA4+9RK8dwpB7mrImCR+iNSbDRhB+ZNHIgHtExXzMdT
tHEq4aAJxEEo3kNEByNZmMLE7Lemm/zZVihwhmG1x8x5KwaoaP0fYWEBacqAS/jx
GgeBAOJtucOHcCpP4SaGV5z574QpLRx1YNVFqgle/RJYTtrofCDE+jfj0gENcxH9
rE0A0gr80fH9ig+3MFkmZxEzxGPGoU4jLhzyJCCn6T+HCRaWZiZ0PB2qpSqtOEG7
mX8z44YRQyidPYcZ9iUPUu62vaxt5LIW4qvk6yUJ8YpmPkAB0hqBSYPi4DJqbClq
0cyY6YNLx12EH8Yu18vjWTva6VwZi/kJTfPZfFCdv7JtDf3OzclV0MkxPNHJLyo2
BaxAyZW2Iyk9IyQ8kG7XNN1NDEOBZXDdYyUdZbxBquIRoPwECK1RCEQoFzF4o8gG
jXgmr+nWCPHCqIlePi2yRWd9Lf1MMyQsRq3uFXgNdvPRJV34HRZ4HNnQZMxUoecY
o2NZ6b9/F8lmU6OnZVVv33BiovSB8qYTq0gpXjryD5zvi2dDD4U07vfWTdk0uOlh
sPQlUSmSfwcxn+0C7EpR7KtNFMB+BOQ6/OFARmidFbY3Nl3Q5ykAIkohoRPSafeS
lNtvhXA8/dhcv4l9NKA5Sy8CAwEAAQ==
-----END PUBLIC KEY-----
)"),
obfuscateKey);
		return runtimeXOR(publicSigningKey, obfuscateKey);
	}

	inline std::string ASPublicKey()
	{
		static const char obfuscateKey = 785;
		static constexpr const auto asVerificationKeyProd1 = compileXOR(::to_array(R"(
-----BEGIN PUBLIC KEY-----
MIICIjANBgkqhkiG9w0BAQEFAAOCAg8AMIICCgKCAgEA+QtJMf6hZ5BjqQvtTY8L
829KDFH7+G8nIgB59KAx0sOa4uouDK3GUvthqvmPQGb6juzWjwn3vuU/wmDuVi0f
b4DnhEhb/obbOSnQCnsLEsA+aM3vcBcBCSjzD5kAqaIXToBLEKmkU1WuNQOCsNuO
sVuvnfJsx+4Z3UzORtFQJgPvdKb7KqE3r8GE6I5xxEKG7ClaMuSdQ3kIfGrRM7Yr
8QsdeNJMU2uPK2RlxcdEc0oUGXHSIKtfcu/ZTDGlnp0CfomuHZet1aSlsVRF0UPb
cYFgyKa4mwd5uLOu1lvIgNSM+o70SenT2lQRWXa+QRgxDgNBnP1XCH9Tanm431NR
mcJQ98oke6JQ9/TOcWLVA0PWzgAIcO4pkC/JMXa7U/5CugfkX2cNfwCbKzUpHRGY
L3ZwUEBpnQcb5+XSQCx1WksQpS3TW1e0TgZawtLy/9s3f3oqXjz8nb8zgt8sPXAc
kqkK57oIueQiDpT6iqjtEWwkXjXmFzJCAqqYKkxs9ULpQVPd2jxorMRCvFJfRqUu
Q4WoaFAXPYN0IGUBU2jd876fg5EBpRpDtFlVtXVc3j3282H19Ok5YatE/gjRYZKa
K7q5Clalrqy8zVbeRrbFszlucWrwv217o5LEJH760TZy2gZANeXURpfV/REJl/uk
u9vgO94hEbVJBYJU0qn/FdkCAwEAAQ==
-----END PUBLIC KEY-----
)"),
obfuscateKey);
		return runtimeXOR(asVerificationKeyProd1, obfuscateKey);
	}

	inline std::string OPDPublicKey()
	{
		static const char obfuscateKey = 785;
		static constexpr const auto opdPublickey = compileXOR(::to_array(R"(
-----BEGIN PUBLIC KEY-----
MIICIjANBgkqhkiG9w0BAQEFAAOCAg8AMIICCgKCAgEAw7HrR35Pyzd+maoD3CLp
sfEkO9om++Yv88X2gEVooM3oo25Ck5Cop1QpC1ciInrSKOEURVRc5ZKGZYpT3Hef
vPbwf9bLCwfF3X7hU3Pg13F/uF+0ViOa4OXMt7sWnTgwPgZ9XrWRkEFwrKDWdyQ5
gDexycNcM/GdVpKKaWgZo1DzUtqpyTuii1vZVNLE1ToRif5RoEXlQjdHcrGEJFuM
bNdd+cMPsXmnu8tywyxGye7ASdsmhXezINDNoVzeDRHYp7C6k61aCm1pzGNuTYG/
NcCJkVI1AS6+H+PUmjSQtk6DYHkobwSPbG19wXeTwlgnv70thGwsBbVEc/daLMmo
I37CR8l6AnwZN9FyfWHJlpLLR3LiqdwyQldwDtcEMuNeeVonCn0MpxO2fLI7xrXm
ZDqJNF9lG3z6vXBcJzsB1AYFTZwKZjP+rsabeF9q7aD6cyuCahojDDJmjErT6+vx
T4vcATl32OWRaeX4oJkHg2Tb7+lFv40j20WVLeSvn+IaitzQJAotR7i/Sc0Odr25
s6BoybTNon5Yl+p3QMClbssWkG9yck9MEyJoN9EP9/EucXXVBLBgzlCAeaYNcOp6
G1e+yRt6IbxI56orejH6jCEhht/tjcYyItdRhsY121Z5gf+7V0ipMY+HlLgySUAH
2eW4ytdY3S/3J5jbue2kCN0CAwEAAQ==
-----END PUBLIC KEY-----
)"),
obfuscateKey);
		return runtimeXOR(opdPublickey, obfuscateKey);
	}

    inline std::string DrivePublicKey()
    {
        static const char obfuscateKey = 785;
        static constexpr const auto drivePublickey = compileXOR(::to_array(R"(
-----BEGIN PUBLIC KEY-----
MIICIjANBgkqhkiG9w0BAQEFAAOCAg8AMIICCgKCAgEAwp9awRoY8rAjzeBhXdLN
YD3UjNMjZ75YYnV+nhWh3n4vuMcOJmRx6G+MfpsHfYnG0AUNsLv+oqFFwVCdyiZu
oIcaK1ZXC0C2VZW7/2O9eem4giJSKP1POPvMd0Tc/F4lMAOepWtNLjh3SMXMIXQB
XQ1Jh/JdWOzXC29EJCSVVgmtwa41LTSTyKMiNL7+CMiGX6YpQdvAMvjP1ULRFLNt
s7cN9i2bfnfYKiLLVsZUQwAsMxjGLKSvpEslYao974G8EAoSxudD7dFSN21LsGbG
Umw9Rpvl9yMsRkZwJJKWL3AiuUHfScamwf1xRltUVrg3f1IFQ7FYZ20Sfaz6U4uf
iQQoVoHGbf8mpAI3myI3EIAN9yiIQFP4xbRYtX7al6tPreWQsLoDzKSnWy2cuVZG
XBPSqBDepb6DlRES/XMcqJcxBKukKzTWFxRs8JnDrGP4R/z9nHy29YeLT8PX9tT4
BudJ3dJiWB1l02+VoMekouWhwh0LMmnoBcDvXElBGLqdaMvgjrEi6h6zPVfzfpoc
8jwrW5RQ6Xi1g6L+lGqdSONqIRqzYbHSJJ8C6GBcOPGmCfuLwdlMAgKMc8rHt6+N
oogymRpzYBlBoWX93mM5ijPzYk3IjpZE2x/xc24qwB3iEu6Eino6uA7w/0Y6JReS
uDHZ7cmenZYSbdfTB5Yo0fMCAwEAAQ==
-----END PUBLIC KEY-----
)"),
obfuscateKey);
        return runtimeXOR(drivePublickey, obfuscateKey);
    }

	inline std::string DriveTestKey()
	{
		static const char obfuscateKey = 123;
		static constexpr const auto driveTestKey = compileXOR(::to_array(R"(
-----BEGIN PUBLIC KEY-----
MIICIjANBgkqhkiG9w0BAQEFAAOCAg8AMIICCgKCAgEAqlHKfIh56DJCZua2kAR5
Z0DzIVVCi8iheMpIcAHc46GUbcF3kdh3KPnLnxgQ5a1ge1k0kFNx/vpUWFICgkq6
17DGmw/iE5275gXPY4Mlstbo+Y1GEq+2WmwZfSNKTPtuzVaUa1Z+zhdGv965ffxm
DVwatXwUIq0vbAQDyKKXAUqhetEACib0BMfs4Vx4rKYoa/S9wAlbcwghp69jsMQh
fL4h/jJr+5yVx8u+1x7rSCf++GJQJhr02OGPxpd6pVAdXJR1vJHEHMhQQteii5kl
Gb9vtA5ngQIts7hoEdjI60BdGjwbkCRFCFX6AqyFBbCK0JPmaqPYAZZ9CTUhyAVH
1MhCCTJwPxHif91WX3tRmT3qqMcRp4Gyo/swnywk2GED/ksbNs1X6Vi/hbt+zMZH
MA8zruvW1zUEAb2wa4CXHyAwG8MTWh9KOa55Os3ivXpuG30yvcmj++k3P4g0S1w9
qgK/LamxNK712ZjwnMSKrAPyLVBsmKLzqBO4BNJBcrUcrvQhLExVkqa0q91+7wo6
FZ/mHkubzk1Oif04/ZSjDKkrZUT4yC86aLzlwvlmrDUxcsn0PRTtSEeNkL3/nKGg
ZFqIoVx4mYv8dY2bG1lYwRIDld2QxM9hIf6xZCVLZwWaIjtaitwxUB8q2/i35NqB
xKrrOFzgzj7lG5ZKen4iBfUCAwEAAQ==
-----END PUBLIC KEY-----
)"), obfuscateKey);
		return runtimeXOR(driveTestKey, obfuscateKey);
	}

#ifdef CREATORTEST
	/* FD-6681: CreatorTest only. The key a test signs its fake image manifests with; empty means the real one.
	 * CREATORTEST is defined by CreatorTest.vcxproj alone, so the Toolkit has no way to change its key. */
	inline std::string &CreatorTestDriveKey()
	{
		static std::string key;
		return key;
	}
#endif

	// FD-6681: the key a drive image or drive upgrade package manifest is verified with: DrivePublicKey().
	inline std::string DriveVerificationKey()
	{
#ifdef CREATORTEST
		if (!CreatorTestDriveKey().empty())
			return CreatorTestDriveKey();
#endif
		return DrivePublicKey();
	}

inline std::string GetSMCPublicKey() {
		static const char obfuscateKey = 701;
		static constexpr const auto publicSigningKey = compileXOR(to_array(R"(
k5j8Lp2qR9sT1vW0xY3zU7bC4mN6oA5dF8gH1jK3lP7qS2tV4wX9yZ0bE3cM6nB8vF1
gJ4kL7pQ0rT2uW5xY8zA1dC4mF6hJ9nK2qP5sU8vW0yZ3bE6cH9jM4lQ7rT1uX5wA8z
D0fG3jK6nB9pR2sV5xY8aC1mF4hJ7kL0oQ3rU6tW9yZ2bE5cH8jM1lN4pR7sV0xY3aD
6fG9kL2oQ5rU8tW1zB4cE7hJ0mN3pR6sV9xY2aD5fG8kL1oQ4rU7tW0zB3cE6hJ9mN2
pR5sV8xY1aD4fG7kL0oQ3rU6tW9zB2cE5hJ8mN1pR4sV7xY0aD3fG6kL9oQ2rU5tW8z
B1cE4hJ7mN0pR3sV6xY9aD2fG5kL8oQ1rU4tW7zB0cE3hJ6mN9pR2sV5xY8aD1fG4kL
7oQ0rU3tW6zB9cE2hJ5mN8pR1sV4xY7aD0fG3kL6oQ9rU2tW5zB8cE1hJ4mN7pR0sV3
xY6aD9fG2kL5oQ8rU1tW4zB7cE0hJ3mN6pR9sV2xY5aD8fG1kL4oQ7rU0tW3zB6cE9h
)"),
				obfuscateKey);

		return runtimeXOR(publicSigningKey, obfuscateKey);
	}
	}
