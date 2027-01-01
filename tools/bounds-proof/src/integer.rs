//! Like Python integers, coefficients must never wrap. Most fit in an i128,
//! even when the register being modelled takes all 64 bits.
use num_bigint::BigInt;
use num_integer::Integer;
use num_traits::ToPrimitive;
use std::cmp::Ordering;
use std::ops::{Add, Mul, Neg, Sub};

#[derive(Clone, Debug, Hash, PartialEq, Eq)]
pub enum Int {
    Small(i128),
    Large(Box<BigInt>),
}

impl Int {
    pub const ZERO: Self = Self::Small(0);
    pub const ONE: Self = Self::Small(1);

    fn from_big(n: BigInt) -> Self {
        match n.to_i128() {
            Some(v) => Self::Small(v),
            None => Self::Large(Box::new(n)),
        }
    }

    fn big(&self) -> BigInt {
        match self {
            Self::Small(n) => BigInt::from(*n),
            Self::Large(n) => (**n).clone(),
        }
    }

    pub fn pow2(bits: u32) -> Self {
        if bits < 127 {
            Self::Small(1i128 << bits)
        } else {
            Self::from_big(BigInt::from(1) << bits)
        }
    }

    pub fn unsigned(text: &str, bits: u32) -> Option<Self> {
        match text {
            "true" => return Some(Self::ONE),
            "false" | "null" => return Some(Self::ZERO),
            _ => {}
        }
        if !matches!(text.as_bytes().first(), Some(b'0'..=b'9' | b'-')) {
            return None;
        }
        if bits < 127 {
            if let Ok(n) = text.parse::<i128>() {
                return Some(Self::Small(n.rem_euclid(1i128 << bits)));
            }
        }
        let n = text.parse::<BigInt>().ok()?;
        Some(Self::from_big(n.mod_floor(&(BigInt::from(1) << bits))))
    }

    pub fn as_u32(&self) -> Option<u32> {
        if let Self::Small(n) = self {
            (*n).try_into().ok()
        } else {
            None
        }
    }

    pub fn as_u64(&self) -> Option<u64> {
        if let Self::Small(n) = self {
            (*n).try_into().ok()
        } else {
            None
        }
    }

    pub fn gcd(&self, other: &Self) -> Self {
        if let (Self::Small(a), Self::Small(b)) = (self, other) {
            let g = a.unsigned_abs().gcd(&b.unsigned_abs());
            if let Ok(n) = i128::try_from(g) {
                return Self::Small(n);
            }
        }
        Self::from_big(self.big().gcd(&other.big()))
    }

    // All divisors in the solver are positive. Integer elimination needs
    // floor division, including for negative constant terms.
    pub fn floor(&self, by: &Self) -> Self {
        debug_assert!(*by > Self::ZERO);
        if let (Self::Small(a), Self::Small(b)) = (self, by) {
            return Self::Small(a.div_euclid(*b));
        }
        Self::from_big(self.big().div_floor(&by.big()))
    }

    pub fn power_of_two(&self) -> Option<u32> {
        if *self <= Self::ZERO {
            return None;
        }
        let n = match self {
            Self::Small(n) => n.trailing_zeros(),
            Self::Large(n) => n.trailing_zeros()?.try_into().ok()?,
        };
        (Self::pow2(n) == *self).then_some(n)
    }
}

impl Ord for Int {
    fn cmp(&self, other: &Self) -> Ordering {
        match (self, other) {
            (Self::Small(a), Self::Small(b)) => a.cmp(b),
            _ => self.big().cmp(&other.big()),
        }
    }
}

impl PartialOrd for Int {
    fn partial_cmp(&self, other: &Self) -> Option<Ordering> {
        Some(self.cmp(other))
    }
}

impl Neg for &Int {
    type Output = Int;
    fn neg(self) -> Int {
        if let Int::Small(n) = self {
            if let Some(v) = n.checked_neg() {
                return Int::Small(v);
            }
        }
        Int::from_big(-self.big())
    }
}

macro_rules! arithmetic {
    ($trait:ident, $op:ident, $checked:ident) => {
        impl $trait for &Int {
            type Output = Int;
            fn $op(self, rhs: &Int) -> Int {
                if let (Int::Small(a), Int::Small(b)) = (self, rhs) {
                    if let Some(v) = a.$checked(*b) {
                        return Int::Small(v);
                    }
                }
                Int::from_big(self.big().$op(rhs.big()))
            }
        }
    };
}
arithmetic!(Add, add, checked_add);
arithmetic!(Sub, sub, checked_sub);
arithmetic!(Mul, mul, checked_mul);

#[cfg(test)]
mod tests {
    use super::Int;
    #[test]
    fn promotion_and_floor() {
        let a = Int::pow2(64);
        let b = &a * &a;
        assert_eq!(b, Int::pow2(128));
        assert_eq!(b.floor(&a), a);
        assert_eq!(Int::Small(-5).floor(&Int::Small(2)), Int::Small(-3));
        assert_eq!(Int::unsigned("-1", 128), Some(&b - &Int::ONE));
        assert_eq!(-&Int::Small(i128::MIN), Int::pow2(127));
    }
}
