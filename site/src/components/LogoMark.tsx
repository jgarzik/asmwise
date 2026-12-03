import { useId } from "react";

interface LogoMarkProps {
  className?: string;
}

export function LogoMark({ className = "h-8 w-8" }: LogoMarkProps) {
  const uid = useId();
  const dieId = `${uid}-die`;
  const goldId = `${uid}-gold`;

  return (
    <svg
      xmlns="http://www.w3.org/2000/svg"
      viewBox="0 0 64 64"
      className={className}
      aria-hidden="true"
    >
      <defs>
        <linearGradient id={dieId} x1="0" y1="0" x2="1" y2="1">
          <stop offset="0%" stopColor="#1b222c" />
          <stop offset="100%" stopColor="#0b0e13" />
        </linearGradient>
        <linearGradient id={goldId} x1="0" y1="0" x2="1" y2="1">
          <stop offset="0%" stopColor="#fbbf24" />
          <stop offset="100%" stopColor="#c97d1d" />
        </linearGradient>
      </defs>
      <rect width="64" height="64" rx="14" fill="#090b0e" />
      <g fill={`url(#${goldId})`}>
        <rect x="18" y="4" width="3" height="7" rx="1" />
        <rect x="25" y="4" width="3" height="7" rx="1" />
        <rect x="32" y="4" width="3" height="7" rx="1" />
        <rect x="39" y="4" width="3" height="7" rx="1" />
        <rect x="46" y="4" width="3" height="7" rx="1" />
        <rect x="18" y="53" width="3" height="7" rx="1" />
        <rect x="25" y="53" width="3" height="7" rx="1" />
        <rect x="32" y="53" width="3" height="7" rx="1" />
        <rect x="39" y="53" width="3" height="7" rx="1" />
        <rect x="46" y="53" width="3" height="7" rx="1" />
        <rect x="4" y="18" width="7" height="3" rx="1" />
        <rect x="4" y="25" width="7" height="3" rx="1" />
        <rect x="4" y="32" width="7" height="3" rx="1" />
        <rect x="4" y="39" width="7" height="3" rx="1" />
        <rect x="4" y="46" width="7" height="3" rx="1" />
        <rect x="53" y="18" width="7" height="3" rx="1" />
        <rect x="53" y="25" width="7" height="3" rx="1" />
        <rect x="53" y="32" width="7" height="3" rx="1" />
        <rect x="53" y="39" width="7" height="3" rx="1" />
        <rect x="53" y="46" width="7" height="3" rx="1" />
      </g>
      <rect
        x="11"
        y="11"
        width="42"
        height="42"
        rx="6"
        fill={`url(#${dieId})`}
        stroke="#2c3747"
        strokeWidth="1.5"
      />
      <circle
        cx="23"
        cy="24"
        r="5"
        fill="none"
        stroke="#d99b38"
        strokeWidth="1.2"
        opacity="0.85"
      />
      <path
        d="M23 17v4m0 6v4m-7-7h4m6 0h4"
        stroke="#d99b38"
        strokeWidth="1.2"
        strokeLinecap="round"
        opacity="0.85"
      />
      <circle
        cx="40.5"
        cy="24"
        r="7.5"
        fill="#101a24"
        stroke={`url(#${goldId})`}
        strokeWidth="2.6"
      />
      <circle
        cx="40.5"
        cy="24"
        r="3.6"
        fill="none"
        stroke="#6ee7b7"
        strokeWidth="1.3"
        opacity="0.9"
      />
      <circle cx="38.2" cy="21.5" r="1.4" fill="#fef3c7" opacity="0.85" />
      <path
        d="M48 25c1.5 10 1 21 0 26.5"
        fill="none"
        stroke={`url(#${goldId})`}
        strokeWidth="1.4"
        strokeDasharray="2 1.6"
        strokeLinecap="round"
      />
      <rect
        x="21"
        y="36"
        width="22"
        height="11"
        rx="2.5"
        fill="#07120e"
        stroke="#10b981"
        strokeWidth="1.5"
      />
      <path
        d="M27.5 41.8l3 3 6-6"
        fill="none"
        stroke="#34d399"
        strokeWidth="2.4"
        strokeLinecap="round"
        strokeLinejoin="round"
      />
    </svg>
  );
}
