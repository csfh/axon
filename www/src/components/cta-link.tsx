import { Link } from "@tanstack/react-router";
import type { ReactNode } from "react";

type Props = {
  to: string;
  children: ReactNode;
  variant?: "primary" | "secondary";
};

const VARIANT = {
  primary: "bg-ink text-white hover:bg-signal hover:text-ink",
  secondary: "text-ink ring-2 ring-inset ring-ink hover:bg-ink hover:text-white",
};

export function CtaLink({ to, children, variant = "primary" }: Props) {
  return (
    <Link
      className={`inline-flex min-h-12 items-center rounded-full px-6 text-base font-semibold transition-colors ${VARIANT[variant]}`}
      to={to as "/"}
    >
      {children}
    </Link>
  );
}
