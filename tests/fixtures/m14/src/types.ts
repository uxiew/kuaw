export type RuleAction = 'PROXY' | 'MOCK' | 'BLOCK';

export interface ProxyRule {
  id: number;
  pattern: string;
  action: RuleAction;
  target: string;
}

export interface TrafficEntry {
  id: number;
  method: string;
  host: string;
  path: string;
  status: number;
  ms: number;
  reqHeaders: string;
  resBody: string;
  matchedRule?: string;
}
