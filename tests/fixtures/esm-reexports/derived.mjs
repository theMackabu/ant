import { Base, helper } from './barrel.mjs';
export class Derived extends Base { name() { return helper(super.name()); } }
