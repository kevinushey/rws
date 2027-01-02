//! Sparse integer polynomials. A row p stands for p >= 0. Terms have a
//! canonical ordering so equivalent constraints share cache entries.
use crate::integer::Int;
use crate::Limits;
use rustc_hash::FxHashMap;
use smallvec::{smallvec, SmallVec};
use std::cmp::Ordering;
use std::rc::Rc;

// Atom numbers follow the lexical order of the names in the LLVM function.
pub type Atom = u32;
pub type Mono = SmallVec<[Atom; 2]>;
pub type Terms = Rc<Vec<(Mono, Int)>>;

// Repeated squaring can double the degree or the coefficient size even
// when there is just one term. Never return a partially expanded product.
const TERMS: usize = 1024;
const DEGREE: usize = 64;
const BITS: u64 = 4096;

#[derive(Clone, Hash, PartialEq, Eq, PartialOrd, Ord, Debug)]
pub struct Poly(Rc<Polynomial>);

// A branch can expand to hundreds of thousands of alternatives that
// share nearly all their constraints. Copy these only when changing one.
#[derive(Clone, Hash, PartialEq, Eq, PartialOrd, Ord, Debug)]
pub struct Polynomial {
    pub terms: Terms,
    pub at: Int,
}

impl std::ops::Deref for Poly {
    type Target = Polynomial;
    fn deref(&self) -> &Polynomial {
        &self.0
    }
}

impl std::ops::DerefMut for Poly {
    fn deref_mut(&mut self) -> &mut Polynomial {
        Rc::make_mut(&mut self.0)
    }
}

pub fn num(n: i128) -> Poly {
    Poly::constant(Int::Small(n))
}

pub fn var(a: Atom) -> Poly {
    Poly::term(smallvec![a], Int::ONE)
}

impl Poly {
    pub fn new(terms: Terms, at: Int) -> Self {
        Self(Rc::new(Polynomial { terms, at }))
    }

    pub fn constant(at: Int) -> Self {
        Self::new(Rc::default(), at)
    }
    pub fn term(m: Mono, c: Int) -> Self {
        if m.is_empty() {
            return Self::constant(c);
        }
        if c == Int::ZERO {
            return num(0);
        }
        Self::new(Rc::new(vec![(m, c)]), Int::ZERO)
    }
    pub fn value(&self) -> Option<&Int> {
        self.terms.is_empty().then_some(&self.at)
    }
    // Every atom denotes an unsigned value or a loop count.
    pub fn nonnegative_coefficients(&self) -> bool {
        self.at >= Int::ZERO && self.terms.iter().all(|(_, k)| *k >= Int::ZERO)
    }

    pub fn is_zero(&self) -> bool {
        self.value() == Some(&Int::ZERO)
    }
    pub fn len(&self) -> usize {
        self.terms.len() + usize::from(self.at != Int::ZERO)
    }
    pub fn atoms(&self) -> impl Iterator<Item = Atom> + '_ {
        self.terms.iter().flat_map(|(m, _)| m.iter().copied())
    }
    pub fn position(&self, m: &Mono) -> Option<usize> {
        self.terms.binary_search_by(|(k, _)| k.cmp(m)).ok()
    }
    pub fn without(&self, i: usize) -> Self {
        let mut result = self.clone();
        Rc::make_mut(&mut result.terms).remove(i);
        result
    }
    pub fn offset(mut self, by: i128) -> Self {
        self.at = &self.at + &Int::Small(by);
        self
    }
    pub fn neg(&self) -> Self {
        Self::new(
            Rc::new(self.terms.iter().map(|(m, c)| (m.clone(), -c)).collect()),
            -&self.at,
        )
    }
    pub fn scale(&self, k: &Int) -> Self {
        if k == &Int::ONE {
            return self.clone();
        }
        if k == &Int::ZERO {
            return num(0);
        }
        Self::new(
            Rc::new(self.terms.iter().map(|(m, c)| (m.clone(), c * k)).collect()),
            &self.at * k,
        )
    }
    pub fn plus(&self, q: &Self) -> Self {
        self.add_scaled(q, &Int::ONE)
    }
    pub fn minus(&self, q: &Self) -> Self {
        self.add_scaled(q, &Int::Small(-1))
    }
    pub fn add_scaled(&self, q: &Self, k: &Int) -> Self {
        if k == &Int::ZERO {
            return self.clone();
        }
        let at = &self.at + &(&q.at * k);
        if q.terms.is_empty() {
            return Self::new(self.terms.clone(), at);
        }
        let mut out = Vec::with_capacity(self.terms.len() + q.terms.len());
        let mut a = self.terms.iter().peekable();
        for (n, d) in q.terms.iter() {
            let mut v = d * k;
            while let Some((m, c)) = a.peek() {
                match m.cmp(n) {
                    Ordering::Less => out.push(a.next().unwrap().clone()),
                    Ordering::Equal => {
                        v = &v + c;
                        a.next();
                        break;
                    }
                    Ordering::Greater => break,
                }
            }
            if v != Int::ZERO {
                out.push((n.clone(), v));
            }
        }
        out.extend(a.cloned());
        Self::new(Rc::new(out), at)
    }
    fn checked(self, limits: &Limits) -> Option<Self> {
        let large = |n: &Int| matches!(n, Int::Large(v) if v.bits() > BITS);
        if self.len() > TERMS || large(&self.at) || self.terms.iter().any(|(_, c)| large(c)) {
            limits.hit("polynomial");
            return None;
        }
        Some(self)
    }

    pub fn times(&self, q: &Self, limits: &Limits) -> Option<Self> {
        if self.len().saturating_mul(q.len()) > TERMS {
            limits.hit("polynomial");
            return None;
        }
        if let Some(k) = self.value() {
            return q.scale(k).checked(limits);
        }
        if let Some(k) = q.value() {
            return self.scale(k).checked(limits);
        }
        let mut out = self.scale(&q.at);
        out.at = Int::ZERO;
        out = out.add_scaled(q, &self.at);
        let terms = Rc::make_mut(&mut out.terms);
        for (a, c) in self.terms.iter() {
            for (b, d) in q.terms.iter() {
                if a.len() + b.len() > DEGREE {
                    limits.hit("polynomial");
                    return None;
                }
                let mut key = a.clone();
                key.extend_from_slice(b);
                key.sort_unstable();
                let v = c * d;
                match terms.binary_search_by(|(m, _)| m.cmp(&key)) {
                    Ok(i) => {
                        let t = &terms[i].1 + &v;
                        if t == Int::ZERO {
                            terms.remove(i);
                        } else {
                            terms[i].1 = t;
                        }
                    }
                    Err(i) => terms.insert(i, (key, v)),
                }
            }
        }
        out.checked(limits)
    }
    pub fn replace(&self, values: &FxHashMap<Atom, Poly>, limits: &Limits) -> Option<Self> {
        if !self.atoms().any(|a| values.contains_key(&a)) {
            return Some(self.clone());
        }
        let mut out = Self::constant(self.at.clone());
        for (m, c) in self.terms.iter() {
            let mut part = Self::constant(c.clone());
            for a in m {
                part = match values.get(a) {
                    Some(v) => part.times(v, limits)?,
                    None => part.times(&var(*a), limits)?,
                };
            }
            out = out.plus(&part).checked(limits)?;
        }
        Some(out)
    }
    // A common divisor of the nonconstant coefficients can be cancelled
    // if the constant is rounded down. None means always true, -1 false.
    pub fn tight(mut self) -> Option<Self> {
        let (mut above, mut below) = (false, false);
        let mut divisor = Int::ZERO;
        for (_, c) in self.terms.iter() {
            above |= *c > Int::ZERO;
            below |= *c < Int::ZERO;
            if divisor != Int::ONE {
                divisor = divisor.gcd(c);
            }
        }
        if !below && self.at >= Int::ZERO {
            return None;
        }
        if !above && self.at < Int::ZERO {
            return Some(num(-1));
        }
        if divisor > Int::ONE {
            for (_, c) in Rc::make_mut(&mut self.terms) {
                *c = c.floor(&divisor);
            }
            self.at = self.at.floor(&divisor);
        }
        Some(self)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn product_growth() {
        let sum = |start| {
            (start..start + 40)
                .map(var)
                .reduce(|p, q| p.plus(&q))
                .unwrap()
        };
        let limits = Limits::default();
        let (a, b) = (sum(0), sum(40));
        assert!(a.times(&b, &limits).is_none());
        let xy = var(0).times(&var(1), &limits).unwrap();
        let values = FxHashMap::from_iter([(0, a), (1, b)]);
        assert!(xy.replace(&values, &limits).is_none());
        assert!(limits.0.borrow().contains("polynomial"));
    }

    #[test]
    fn single_term_growth() {
        let limits = Limits::default();
        let mut x = var(0);
        for _ in 0..DEGREE.ilog2() {
            x = x.times(&x, &limits).unwrap();
        }
        assert!(x.times(&x, &limits).is_none());
        let large = Poly::constant(Int::pow2(BITS as u32 / 2));
        assert!(large.times(&large, &limits).is_none());
    }

    #[test]
    fn products_and_rounding() {
        let (x, y) = (var(0), var(1));
        let limits = Limits::default();
        assert_eq!(
            x.plus(&y).times(&x.minus(&y), &limits).unwrap(),
            x.times(&x, &limits)
                .unwrap()
                .minus(&y.times(&y, &limits).unwrap())
        );
        assert_eq!(
            x.scale(&Int::Small(3)).offset(-4).tight(),
            Some(x.offset(-2))
        );
    }
}
